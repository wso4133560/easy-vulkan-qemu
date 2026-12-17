#include "main_window.h"

#include "diagnostics_page.h"
#include "h264_recorder.h"
#include <QDateTime>
#include <QStandardPaths>
#include "launcher_config.h"
#include "vm_console.h"
#include "vm_session.h"
#include "vm_settings_dialog.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QMimeData>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>

namespace launcher {

namespace {

enum class Symbol {
    Screen, Add, Import, Play, Pause, Power, Reset, Stop, Settings, Logs, Overview, More,
};

QIcon icon(Symbol symbol, const QColor &color = QColor(QStringLiteral("#335766")))
{
    QIcon result;
    for (const auto mode : {QIcon::Normal, QIcon::Disabled}) {
        QPixmap pixmap(40, 40);
        pixmap.setDevicePixelRatio(2);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor ink = mode == QIcon::Normal ? color : QColor(QStringLiteral("#8ca0a8"));
        painter.setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        switch (symbol) {
        case Symbol::Screen:
            painter.drawRoundedRect(QRectF(2.5, 3.5, 15, 10.5), 2, 2);
            painter.drawLine(QPointF(10, 14), QPointF(10, 17.5));
            painter.drawLine(QPointF(6.5, 17.5), QPointF(13.5, 17.5));
            break;
        case Symbol::Add:
            painter.drawLine(QPointF(10, 4), QPointF(10, 16));
            painter.drawLine(QPointF(4, 10), QPointF(16, 10));
            break;
        case Symbol::Import:
            painter.drawLine(QPointF(10, 2.8), QPointF(10, 12.5));
            painter.drawPolyline(QPolygonF{QPointF(6.5, 9), QPointF(10, 12.5), QPointF(13.5, 9)});
            painter.drawPolyline(QPolygonF{QPointF(3.5, 12), QPointF(3.5, 16.8),
                                           QPointF(16.5, 16.8), QPointF(16.5, 12)});
            break;
        case Symbol::Play:
            painter.setBrush(ink);
            painter.drawPolygon(QPolygonF{QPointF(6, 4), QPointF(15.5, 10), QPointF(6, 16)});
            break;
        case Symbol::Pause:
            painter.setBrush(ink);
            painter.drawRoundedRect(QRectF(5.5, 4, 2, 12), 0.5, 0.5);
            painter.drawRoundedRect(QRectF(12.5, 4, 2, 12), 0.5, 0.5);
            break;
        case Symbol::Power:
            painter.drawArc(QRectF(3.4, 4.4, 13.2, 13.2), 123 * 16, 293 * 16);
            painter.drawLine(QPointF(10, 2.6), QPointF(10, 10));
            break;
        case Symbol::Reset:
            painter.drawArc(QRectF(3.5, 3.5, 13, 13), 40 * 16, 280 * 16);
            painter.drawPolyline(QPolygonF{QPointF(16.7, 3.8), QPointF(16.7, 8.0),
                                           QPointF(12.5, 8.0)});
            break;
        case Symbol::Stop:
            painter.setBrush(ink);
            painter.drawRoundedRect(QRectF(5, 5, 10, 10), 1, 1);
            break;
        case Symbol::Settings:
            painter.drawLine(QPointF(4, 6), QPointF(16, 6));
            painter.drawLine(QPointF(4, 14), QPointF(16, 14));
            painter.drawLine(QPointF(8, 3), QPointF(8, 9));
            painter.drawLine(QPointF(12, 11), QPointF(12, 17));
            break;
        case Symbol::Logs:
            painter.drawRoundedRect(QRectF(3, 3.5, 14, 13), 2, 2);
            painter.drawPolyline(QPolygonF{QPointF(6, 7.8), QPointF(8, 10), QPointF(6, 12.2)});
            painter.drawLine(QPointF(10.5, 12.2), QPointF(14, 12.2));
            break;
        case Symbol::Overview:
            painter.drawRoundedRect(QRectF(3.3, 3.3, 5.3, 5.3), 1, 1);
            painter.drawRoundedRect(QRectF(11.4, 3.3, 5.3, 5.3), 1, 1);
            painter.drawRoundedRect(QRectF(3.3, 11.4, 5.3, 5.3), 1, 1);
            painter.drawRoundedRect(QRectF(11.4, 11.4, 5.3, 5.3), 1, 1);
            break;
        case Symbol::More:
            painter.setBrush(ink);
            for (const qreal x : {4.5, 10.0, 15.5}) {
                painter.drawEllipse(QPointF(x, 10), 0.9, 0.9);
            }
            break;
        }
        painter.end();
        result.addPixmap(pixmap, mode);
    }
    return result;
}

struct StateLabel {
    QString text;
    QColor color;
    QColor background;
};

StateLabel stateLabel(VmSession::State state)
{
    switch (state) {
    case VmSession::State::Preparing:
        return {QStringLiteral("正在准备"), QColor("#715007"), QColor("#fff0c9")};
    case VmSession::State::Starting:
        return {QStringLiteral("正在启动"), QColor("#715007"), QColor("#fff0c9")};
    case VmSession::State::Running:
        return {QStringLiteral("运行中"), QColor("#076b54"), QColor("#d9f2e7")};
    case VmSession::State::Paused:
        return {QStringLiteral("已暂停"), QColor("#785009"), QColor("#ffefc5")};
    case VmSession::State::ShuttingDown:
        return {QStringLiteral("正在关机"), QColor("#715007"), QColor("#fff0c9")};
    case VmSession::State::Error:
        return {QStringLiteral("发生错误"), QColor("#a3382b"), QColor("#fae4dc")};
    case VmSession::State::Stopped:
        return {QStringLiteral("已停止"), QColor("#4a616b"), QColor("#e7eef2")};
    }
    Q_UNREACHABLE();
}

constexpr int ProfileIdRole = Qt::UserRole;
constexpr int ProfileNameRole = Qt::UserRole + 1;
constexpr int ProfileStateRole = Qt::UserRole + 2;

class LibraryDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        return {190, 62};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const auto state = stateLabel(static_cast<VmSession::State>(index.data(ProfileStateRole).toInt()));
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        const QRect box = option.rect.adjusted(2, 3, -2, -3);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (selected || hovered) {
            painter->setPen(selected ? QPen(QColor("#a9cec8")) : QPen(Qt::NoPen));
            painter->setBrush(selected ? QColor("#daeeeb") : QColor("#e9f1f3"));
            painter->drawRoundedRect(box.adjusted(0, 0, -1, -1), 7, 7);
        }
        if (selected) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#188477"));
            painter->drawRoundedRect(QRect(box.x() + 1, box.y() + 11, 3, box.height() - 22), 1, 1);
        }
        const QRect tile(box.x() + 13, box.y() + 12, 32, 32);
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? QColor("#c7e5df") : QColor("#e2ebee"));
        painter->drawRoundedRect(tile, 6, 6);
        static const auto screen = icon(Symbol::Screen);
        screen.paint(painter, tile.adjusted(6, 6, -6, -6));

        const int textX = tile.right() + 10;
        const QRect titleBox(textX, box.y() + 7, box.right() - textX - 9, 22);
        auto nameFont = option.font;
        nameFont.setWeight(QFont::DemiBold);
        painter->setFont(nameFont);
        painter->setPen(QColor("#182e38"));
        const auto name = index.data(ProfileNameRole).toString();
        painter->drawText(titleBox, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(nameFont).elidedText(name, Qt::ElideRight, titleBox.width()));

        painter->setPen(Qt::NoPen);
        painter->setBrush(state.color);
        painter->drawEllipse(QPointF(textX + 3.5, box.y() + 39), 3.5, 3.5);
        auto statusFont = option.font;
        statusFont.setPointSizeF(qMax(8.0, statusFont.pointSizeF() - 0.7));
        painter->setFont(statusFont);
        painter->setPen(state.color);
        painter->drawText(QRect(textX + 13, box.y() + 28, titleBox.width() - 13, 21),
                          Qt::AlignLeft | Qt::AlignVCenter, state.text);
        painter->restore();
    }
};

class MonitorMotif final : public QWidget {
public:
    explicit MonitorMotif(QWidget *parent)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

    QSize sizeHint() const override { return {240, 126}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const qreal scale = qMin(width() / 220.0, height() / 126.0);
        painter.translate((width() - 220 * scale) / 2, (height() - 126 * scale) / 2);
        painter.scale(scale, scale);
        painter.setPen(QPen(QColor("#31535c"), 1));
        painter.setBrush(QColor("#1c3b45"));
        painter.drawRoundedRect(QRectF(52, 18, 120, 74), 9, 9);
        painter.setPen(QPen(QColor("#557982"), 1.25));
        painter.setBrush(QColor("#244a53"));
        painter.drawRoundedRect(QRectF(26, 33, 124, 76), 9, 9);
        painter.setPen(QPen(QColor("#76b7ac"), 1.5));
        painter.setBrush(QColor("#142f39"));
        painter.drawRoundedRect(QRectF(38, 43, 100, 54), 5, 5);
        painter.setPen(QPen(QColor("#75c3ae"), 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF{QPointF(55, 80), QPointF(67, 80), QPointF(76, 63),
                                       QPointF(86, 86), QPointF(96, 73), QPointF(118, 73)});
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#76c8b7"));
        painter.drawEllipse(QPointF(170, 58), 4.5, 4.5);
        painter.setBrush(QColor("#48787f"));
        painter.drawEllipse(QPointF(184, 43), 3, 3);
        painter.drawEllipse(QPointF(190, 77), 2.6, 2.6);
    }
};

QLabel *label(const QString &text, const QString &name, QWidget *parent)
{
    auto *widget = new QLabel(text, parent);
    widget->setObjectName(name);
    widget->setTextFormat(Qt::PlainText);
    return widget;
}

QToolButton *toolButton(QWidget *parent, QAction *action, const QString &name = {})
{
    auto *button = new QToolButton(parent);
    button->setDefaultAction(action);
    button->setObjectName(name.isEmpty() ? action->objectName() + QStringLiteral("Button") : name);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setIconSize(QSize(16, 16));
    return button;
}

void addDetail(QGridLayout *layout, int row, const QString &title, QLabel *value)
{
    auto *heading = label(title, QStringLiteral("muted"), value->parentWidget());
    layout->addWidget(heading, row, 0, Qt::AlignTop);
    value->setWordWrap(true);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(value, row, 1);
}

QString memoryLabel(int memoryMiB)
{
    if (memoryMiB % 1024 == 0) {
        return QStringLiteral("%1 GiB").arg(memoryMiB / 1024);
    }
    return QStringLiteral("%1 MiB").arg(memoryMiB);
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("QEMU Workbench"));
    setObjectName(QStringLiteral("qemuWorkbench"));
    setWindowIcon(icon(Symbol::Screen, QColor("#08766b")));
    setFont(QFont(QStringLiteral("Segoe UI"), 10));
    setMinimumSize(920, 590);
    resize(1210, 760);
    m_profiles = m_store.load(&m_storeError);
    buildActions();
    buildWindow();
    refreshLibrary();
}

void MainWindow::buildActions()
{
    const auto makeAction = [this](const QString &text, const QString &name, Symbol symbol,
                                   const QKeySequence &shortcut = {},
                                   const QColor &color = QColor("#335766")) {
        auto *action = new QAction(icon(symbol, color), text, this);
        action->setObjectName(name);
        if (!shortcut.isEmpty()) {
            action->setShortcut(shortcut);
        }
        addAction(action);
        return action;
    };

    m_createAction = makeAction(QStringLiteral("新建虚拟机"), QStringLiteral("createVm"), Symbol::Add,
                                QKeySequence::New);
    m_importDiskAction = makeAction(QStringLiteral("导入现有磁盘…"), QStringLiteral("importDisk"),
                                    Symbol::Import, QKeySequence::Open);
    m_importProfilesAction = makeAction(QStringLiteral("导入配置文件…"), QStringLiteral("importProfiles"),
                                        Symbol::Import);
    m_editAction = makeAction(QStringLiteral("设置"), QStringLiteral("editVm"), Symbol::Settings,
                              QKeySequence(Qt::CTRL | Qt::Key_Comma));
    m_duplicateAction = new QAction(QStringLiteral("复制虚拟机设置…"), this);
    m_duplicateAction->setObjectName(QStringLiteral("duplicateVm"));
    m_removeAction = new QAction(QStringLiteral("从虚拟机库移除…"), this);
    m_removeAction->setObjectName(QStringLiteral("removeVm"));
    m_startAction = makeAction(QStringLiteral("启动"), QStringLiteral("startVm"), Symbol::Play,
                               {}, Qt::white);
    m_pauseAction = makeAction(QStringLiteral("暂停"), QStringLiteral("pauseVm"), Symbol::Pause);
    m_resumeAction = makeAction(QStringLiteral("恢复"), QStringLiteral("resumeVm"), Symbol::Play);
    m_shutdownAction = makeAction(QStringLiteral("关机"), QStringLiteral("shutdownVm"), Symbol::Power);
    m_shutdownAction->setToolTip(QStringLiteral("向客户机发送正常关机请求"));
    m_resetAction = makeAction(QStringLiteral("重置…"), QStringLiteral("resetVm"), Symbol::Reset);
    m_forceAction = makeAction(QStringLiteral("强制停止…"), QStringLiteral("forceStopVm"), Symbol::Stop);
    m_consoleAction = makeAction(QStringLiteral("打开控制台"), QStringLiteral("openConsole"), Symbol::Screen,
                                 QKeySequence(Qt::CTRL | Qt::Key_2));

    connect(m_createAction, &QAction::triggered, this, &MainWindow::createProfile);
    connect(m_importDiskAction, &QAction::triggered, this, &MainWindow::importDisk);
    connect(m_importProfilesAction, &QAction::triggered, this, &MainWindow::importProfiles);
    connect(m_editAction, &QAction::triggered, this, &MainWindow::editProfile);
    connect(m_duplicateAction, &QAction::triggered, this, &MainWindow::duplicateProfile);
    connect(m_removeAction, &QAction::triggered, this, &MainWindow::removeProfile);
    connect(m_startAction, &QAction::triggered, this, &MainWindow::startSelected);
    connect(m_forceAction, &QAction::triggered, this, &MainWindow::forceStopSelected);
    connect(m_pauseAction, &QAction::triggered, this, [this] {
        if (auto *session = selectedSession()) {
            session->setPaused(true);
        }
    });
    connect(m_resumeAction, &QAction::triggered, this, [this] {
        if (auto *session = selectedSession()) {
            session->setPaused(false);
        }
    });
    connect(m_shutdownAction, &QAction::triggered, this, [this] {
        if (auto *session = selectedSession()) {
            session->shutdown();
        }
    });
    connect(m_resetAction, &QAction::triggered, this, [this] {
        auto *session = selectedSession();
        const auto *profile = selectedProfile();
        if (!session || !profile) {
            return;
        }
        QMessageBox dialog(QMessageBox::Warning, QStringLiteral("重置虚拟机"),
                           QStringLiteral("立即重置 %1？客户机未保存的更改可能会丢失。").arg(profile->name),
                           QMessageBox::NoButton, this);
        dialog.setTextFormat(Qt::PlainText);
        auto *reset = dialog.addButton(QStringLiteral("重置"), QMessageBox::DestructiveRole);
        auto *cancel = dialog.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        dialog.setDefaultButton(cancel);
        dialog.exec();
        if (dialog.clickedButton() == reset) {
            session->reset();
        }
    });
    connect(m_consoleAction, &QAction::triggered, this, [this] { m_tabs->setCurrentIndex(1); });
}

void MainWindow::buildWindow()
{
    auto *central = new QWidget(this);
    central->setObjectName(QStringLiteral("workbench"));
    central->setStyleSheet(QStringLiteral(R"(
        QWidget#workbench, QStackedWidget#workspace { background: #f4f7f8; color: #1b333e; }
        QLabel { color: #243e49; }
        QLabel#muted { color: #4c6570; }
        QFrame#brandBar { background: #162d38; border-bottom: 1px solid #264751; }
        QLabel#brand { color: #f1f8f8; font-size: 19px; font-weight: 650; }
        QToolButton#fileMenu { color: #deeaed; background: #213d48; border: 1px solid #33525d;
                               padding: 5px 20px 5px 10px; }
        QToolButton#fileMenu:hover { background: #33525d; }
        QMenu { background: white; border: 1px solid #cddce1; color: #28414d; padding: 4px; }
        QMenu::item { padding: 7px 34px 7px 12px; }
        QMenu::item:selected { background: #dcefea; color: #145c52; }
        QMenu::item:disabled { color: #8a9ca4; }
        QMenu::separator { height: 1px; background: #dfebee; margin: 4px 7px; }
        QFrame#library { background: #edf3f5; border-right: 1px solid #d9e5e9; }
        QLabel#libraryTitle { color: #223e4a; font-weight: 700; font-size: 15px; }
        QListWidget#vmLibrary { background: transparent; border: none; outline: 0; }
        QListWidget#vmLibrary::item { border: none; }
        QSplitter::handle { background: #dce7eb; }
        QSplitter::handle:hover { background: #9dc0bc; }
        QFrame#footerBar { background: #f9fbfc; border-top: 1px solid #dce6e9; }
        QLabel#footerText { color: #496671; font-size: 12px; }
        QLabel#vmTitle { color: #122c37; font-weight: 700; font-size: 29px; }
        QLabel#vmSubtitle { color: #496773; }
        QLabel#sectionTitle { color: #193745; font-weight: 700; font-size: 16px; }
        QFrame#detailsCard, QFrame#metricCard { background: white; border: 1px solid #dce7eb;
                                               border-radius: 8px; }
        QLabel#metricKey { color: #4c6570; font-size: 12px; }
        QFrame#statusHero { background: #183541; border: 1px solid #254a55; border-radius: 9px; }
        QLabel#heroTitle { color: #f0fbfc; font-size: 24px; font-weight: 700; }
        QLabel#heroDetail { color: #c1dadd; }
        QPushButton#heroConsoleButton { background: #284c57; color: #f2fcfc; border-color: #436a75; }
        QPushButton#heroConsoleButton:hover { background: #365f69; border-color: #79a8ac; }
        QToolButton, QPushButton { color: #264451; background: white; border: 1px solid #cddce1;
                                  border-radius: 6px; padding: 6px 10px; }
        QToolButton[popupMode="2"] { padding-right: 18px; }
        QToolButton::menu-indicator { subcontrol-position: center right; right: 6px; }
        QToolButton:hover, QPushButton:hover { background: #e8f3f0; border-color: #a1c6bf; }
        QToolButton:pressed, QPushButton:pressed { background: #d6ebe6; }
        QToolButton:focus, QPushButton:focus { border-color: #207e73; }
        QToolButton:disabled, QPushButton:disabled { color: #788d94; background: #edf2f4;
                                                     border-color: #e0e8eb; }
        QPushButton#createVmButton, QToolButton#startVmButton { background: #08776c; color: white;
                 border-color: #08776c; font-weight: 650; padding: 7px 13px; }
        QPushButton#createVmButton:hover, QToolButton#startVmButton:hover { background: #09675f; }
        QPushButton#createVmButton:disabled, QToolButton#startVmButton:disabled {
                 color: #788d94; background: #edf2f4; border-color: #e0e8eb; }
        QTabWidget::pane { background: #f4f7f8; border: 0; border-top: 1px solid #d7e4e9; }
        QTabBar::tab { background: transparent; color: #385764; padding: 9px 15px;
                       border: 0; border-bottom: 2px solid transparent; }
        QTabBar::tab:selected { color: #09685e; font-weight: 700; border-bottom-color: #138477; }
        QTabBar::tab:hover { background: #eaf1f3; }
        QLabel#runError { color: #982f24; background: #fcf0eb; border: 1px solid #efd4ca;
                          border-radius: 6px; padding: 7px 10px; }
        QFrame#consoleFrame { background: #101d26; border: 1px solid #263d49; border-radius: 7px; }
        QPlainTextEdit#sessionLog { background: #10242d; color: #e3eff1; border: 1px solid #263e49;
                                    border-radius: 7px; padding: 7px; selection-background-color: #31656a; }
        QLineEdit#logSearch { background: white; color: #203c49; border: 1px solid #c6d7dc;
                              border-radius: 6px; padding: 6px 9px; }
        QLineEdit#logSearch:focus { border-color: #207e73; }
        QFrame#emptyCard { background: white; border: 1px solid #dce7eb; border-radius: 10px; }
        QLabel#emptyTitle { color: #173641; font-size: 26px; font-weight: 700; }
        QLabel#emptyIcon { background: #dff2ed; border: 1px solid #cce7df; border-radius: 16px; }
    )"));
    setCentralWidget(central);
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *brandBar = new QFrame(central);
    brandBar->setObjectName(QStringLiteral("brandBar"));
    auto *brandLayout = new QHBoxLayout(brandBar);
    brandLayout->setContentsMargins(18, 10, 19, 10);
    brandLayout->setSpacing(10);
    auto *brandIcon = new QLabel(brandBar);
    brandIcon->setPixmap(icon(Symbol::Screen, QColor("#8de0cc")).pixmap(QSize(25, 25)));
    brandLayout->addWidget(brandIcon);
    brandLayout->addWidget(label(QStringLiteral("QEMU Workbench"), QStringLiteral("brand"), brandBar));
    brandLayout->addStretch();
    auto *file = new QToolButton(brandBar);
    file->setText(QStringLiteral("文件"));
    file->setObjectName(QStringLiteral("fileMenu"));
    file->setPopupMode(QToolButton::InstantPopup);
    auto *fileMenu = new QMenu(file);
    fileMenu->addAction(m_createAction);
    fileMenu->addAction(m_importDiskAction);
    fileMenu->addAction(m_importProfilesAction);
    fileMenu->addSeparator();
    auto *quit = fileMenu->addAction(QStringLiteral("退出"), QKeySequence::Quit, this, &QWidget::close);
    addAction(quit);
    file->setMenu(fileMenu);
    brandLayout->addWidget(file);
    root->addWidget(brandBar);

    auto *splitter = new QSplitter(Qt::Horizontal, central);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(2);
    splitter->addWidget(buildLibrary(splitter));
    splitter->addWidget(buildWorkspace(splitter));
    splitter->setSizes({235, 975});
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    auto *footer = new QFrame(central);
    footer->setObjectName(QStringLiteral("footerBar"));
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(18, 5, 18, 5);
    footerLayout->setSpacing(12);
    m_footer = label({}, QStringLiteral("footerText"), footer);
    m_footer->setWordWrap(true);
    footerLayout->addWidget(m_footer, 1);
    m_cancelExitButton = new QPushButton(QStringLiteral("取消退出"), footer);
    connect(m_cancelExitButton, &QPushButton::clicked, this, [this] {
        m_exitWhenStopped = false;
        refreshSelected();
    });
    footerLayout->addWidget(m_cancelExitButton);
    m_cancelExitButton->hide();
    root->addWidget(footer);
}

QWidget *MainWindow::buildLibrary(QWidget *parent)
{
    auto *panel = new QFrame(parent);
    panel->setObjectName(QStringLiteral("library"));
    panel->setMinimumWidth(202);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(12, 14, 12, 12);
    layout->setSpacing(10);
    auto *heading = new QHBoxLayout;
    heading->setContentsMargins(4, 0, 0, 0);
    heading->addWidget(label(QStringLiteral("虚拟机库"), QStringLiteral("libraryTitle"), panel));
    heading->addStretch();
    auto *add = toolButton(panel, m_createAction, QStringLiteral("libraryCreateVmButton"));
    add->setToolButtonStyle(Qt::ToolButtonIconOnly);
    add->setToolTip(QStringLiteral("新建虚拟机（Ctrl+N）"));
    heading->addWidget(add);
    auto *import = new QToolButton(panel);
    import->setObjectName(QStringLiteral("importVmButton"));
    import->setIcon(icon(Symbol::Import));
    import->setIconSize(QSize(16, 16));
    import->setAccessibleName(QStringLiteral("导入"));
    import->setToolTip(QStringLiteral("导入磁盘或配置"));
    import->setPopupMode(QToolButton::InstantPopup);
    auto *importMenu = new QMenu(import);
    importMenu->addAction(m_importDiskAction);
    importMenu->addAction(m_importProfilesAction);
    import->setMenu(importMenu);
    heading->addWidget(import);
    layout->addLayout(heading);

    m_library = new QListWidget(panel);
    m_library->setObjectName(QStringLiteral("vmLibrary"));
    m_library->setAccessibleName(QStringLiteral("虚拟机库"));
    m_library->setUniformItemSizes(true);
    m_library->setMouseTracking(true);
    m_library->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_library->setItemDelegate(new LibraryDelegate(m_library));
    connect(m_library, &QListWidget::currentItemChanged, this, &MainWindow::changeSelection);
    connect(m_library, &QListWidget::itemDoubleClicked, this, [this] { m_consoleAction->trigger(); });
    m_library->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_library, &QListWidget::customContextMenuRequested, this, [this](const QPoint &point) {
        if (auto *item = m_library->itemAt(point)) {
            m_library->setCurrentItem(item);
            QMenu menu(m_library);
            menu.addAction(m_startAction);
            menu.addAction(m_consoleAction);
            menu.addSeparator();
            menu.addAction(m_editAction);
            menu.addAction(m_duplicateAction);
            menu.addAction(m_removeAction);
            menu.exec(m_library->viewport()->mapToGlobal(point));
        }
    });
    layout->addWidget(m_library, 1);
    m_libraryCount = label({}, QStringLiteral("muted"), panel);
    layout->addWidget(m_libraryCount);
    return panel;
}

QWidget *MainWindow::buildWorkspace(QWidget *parent)
{
    m_workspace = new QStackedWidget(parent);
    m_workspace->setObjectName(QStringLiteral("workspace"));
    m_emptyPage = buildEmptyState(m_workspace);
    m_vmPage = new QWidget(m_workspace);
    auto *layout = new QVBoxLayout(m_vmPage);
    layout->setContentsMargins(22, 15, 22, 14);
    layout->setSpacing(12);

    auto *header = new QHBoxLayout;
    auto *titles = new QVBoxLayout;
    titles->setSpacing(2);
    m_title = label({}, QStringLiteral("vmTitle"), m_vmPage);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_subtitle = label({}, QStringLiteral("vmSubtitle"), m_vmPage);
    m_subtitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    titles->addWidget(m_title);
    titles->addWidget(m_subtitle);
    header->addLayout(titles, 1);
    m_state = label({}, QStringLiteral("vmState"), m_vmPage);
    header->addWidget(m_state, 0, Qt::AlignVCenter);
    layout->addLayout(header);

    auto *controls = new QHBoxLayout;
    controls->setSpacing(6);
    for (auto *action : {m_startAction, m_shutdownAction, m_pauseAction, m_resumeAction, m_resetAction}) {
        controls->addWidget(toolButton(m_vmPage, action));
    }
    controls->addStretch();
    controls->addWidget(toolButton(m_vmPage, m_editAction));
    auto *more = new QToolButton(m_vmPage);
    more->setObjectName(QStringLiteral("vmMoreButton"));
    more->setIcon(icon(Symbol::More));
    more->setIconSize(QSize(16, 16));
    more->setAccessibleName(QStringLiteral("更多虚拟机操作"));
    more->setToolTip(QStringLiteral("复制、移除和强制停止"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto *actionsMenu = new QMenu(more);
    actionsMenu->addAction(m_duplicateAction);
    actionsMenu->addAction(m_removeAction);
    actionsMenu->addSeparator();
    actionsMenu->addAction(m_forceAction);
    more->setMenu(actionsMenu);
    controls->addWidget(more);
    layout->addLayout(controls);

    m_tabs = new QTabWidget(m_vmPage);
    m_tabs->setObjectName(QStringLiteral("vmTabs"));
    m_tabs->setIconSize(QSize(16, 16));
    m_tabs->addTab(buildOverview(m_tabs), icon(Symbol::Overview), QStringLiteral("概览"));
    m_tabs->addTab(buildConsole(m_tabs), icon(Symbol::Screen), QStringLiteral("控制台"));
    m_tabs->addTab(buildLogs(m_tabs), icon(Symbol::Logs), QStringLiteral("日志"));
    m_diagnosticsPage = new DiagnosticsPage(m_tabs);
    m_tabs->addTab(m_diagnosticsPage, icon(Symbol::Settings), QStringLiteral("诊断"));
    layout->addWidget(m_tabs, 1);
    m_workspace->addWidget(m_emptyPage);
    m_workspace->addWidget(m_vmPage);
    return m_workspace;
}

QWidget *MainWindow::buildOverview(QWidget *parent)
{
    auto *page = new QWidget(parent);
    page->setObjectName(QStringLiteral("vmOverview"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(10);

    auto *hero = new QFrame(page);
    hero->setObjectName(QStringLiteral("statusHero"));
    auto *heroLayout = new QHBoxLayout(hero);
    heroLayout->setContentsMargins(19, 11, 16, 11);
    auto *status = new QVBoxLayout;
    status->setSpacing(4);
    m_statusDetail = label({}, QStringLiteral("heroDetail"), hero);
    m_statusDetail->setWordWrap(true);
    status->addStretch();
    status->addWidget(label(QStringLiteral("客户机控制台"), QStringLiteral("heroTitle"), hero));
    status->addWidget(m_statusDetail);
    status->addSpacing(3);
    auto *console = new QPushButton(m_consoleAction->icon(), m_consoleAction->text(), hero);
    console->setIcon(icon(Symbol::Screen, QColor("#d6eeec")));
    console->setObjectName(QStringLiteral("heroConsoleButton"));
    console->setToolTip(QStringLiteral("打开控制台（Ctrl+2）"));
    connect(console, &QPushButton::clicked, m_consoleAction, &QAction::trigger);
    status->addWidget(console, 0, Qt::AlignLeft);
    status->addStretch();
    heroLayout->addLayout(status, 3);
    heroLayout->addWidget(new MonitorMotif(hero), 2);
    layout->addWidget(hero);

    auto *metrics = new QHBoxLayout;
    metrics->setSpacing(10);
    const auto metric = [metrics, page](QLabel *&value, const QString &key, const QString &name) {
        auto *card = new QFrame(page);
        card->setObjectName(QStringLiteral("metricCard"));
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setSpacing(3);
        cardLayout->setContentsMargins(12, 8, 12, 8);
        cardLayout->addWidget(label(key, QStringLiteral("metricKey"), card));
        value = label({}, name, card);
        value->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 650;"));
        cardLayout->addWidget(value);
        metrics->addWidget(card, 1);
    };
    metric(m_resourceSummary, QStringLiteral("已分配资源"), QStringLiteral("vmResourceSummary"));
    metric(m_diskSummary, QStringLiteral("可写存储"), QStringLiteral("vmDiskSummary"));
    metric(m_displaySummary, QStringLiteral("图形设备"), QStringLiteral("vmDisplaySummary"));
    layout->addLayout(metrics);

    auto *details = new QFrame(page);
    details->setObjectName(QStringLiteral("detailsCard"));
    auto *detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(13, 8, 13, 10);
    detailsLayout->setSpacing(6);
    auto *detailsHeader = new QHBoxLayout;
    detailsHeader->addWidget(label(QStringLiteral("虚拟机与会话"), QStringLiteral("sectionTitle"), details));
    detailsHeader->addStretch();
    auto *preview = new QPushButton(QStringLiteral("启动参数"), details);
    preview->setObjectName(QStringLiteral("commandPreviewButton"));
    connect(preview, &QPushButton::clicked, this, &MainWindow::showCommand);
    detailsHeader->addWidget(preview);
    auto *diagnostics = new QPushButton(QStringLiteral("打开诊断"), details);
    connect(diagnostics, &QPushButton::clicked, this, [this] { m_tabs->setCurrentWidget(m_diagnosticsPage); });
    detailsHeader->addWidget(diagnostics);
    detailsLayout->addLayout(detailsHeader);

    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(4);
    grid->setColumnStretch(1, 1);
    m_hardwareValue = label({}, QStringLiteral("vmHardware"), details);
    m_storageValue = label({}, QStringLiteral("vmStorage"), details);
    m_controlValue = label({}, QStringLiteral("vmControlStatus"), details);
    m_backendValue = label({}, QStringLiteral("vmVulkanStatus"), details);
    m_guestEvidence = label({}, QStringLiteral("vmExecutionEvidence"), details);
    addDetail(grid, 0, QStringLiteral("平台与网络"), m_hardwareValue);
    addDetail(grid, 1, QStringLiteral("可写磁盘"), m_storageValue);
    addDetail(grid, 2, QStringLiteral("QMP 控制"), m_controlValue);
    addDetail(grid, 3, QStringLiteral("图形后端状态"), m_backendValue);
    addDetail(grid, 4, QStringLiteral("Vulkan 执行证据"), m_guestEvidence);
    detailsLayout->addLayout(grid);
    layout->addWidget(details);
    m_sessionError = label({}, QStringLiteral("runError"), page);
    m_sessionError->setWordWrap(true);
    m_sessionError->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_sessionError->hide();
    layout->addWidget(m_sessionError);
    layout->addStretch(1);
    return page;
}

QWidget *MainWindow::buildConsole(QWidget *parent)
{
    auto *page = new QWidget(parent);
    page->setObjectName(QStringLiteral("vmConsolePage"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 11, 0, 0);
    layout->setSpacing(7);
    auto *bar = new QHBoxLayout;
    m_consoleStatus = label({}, QStringLiteral("consoleStatus"), page);
    m_consoleStatus->setWordWrap(true);
    bar->addWidget(m_consoleStatus, 1);
    m_consoleAddress = label({}, QStringLiteral("consoleAddress"), page);
    m_consoleAddress->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bar->addWidget(m_consoleAddress);
    m_reconnectButton = new QPushButton(icon(Symbol::Reset), QStringLiteral("重连"), page);
    m_reconnectButton->setObjectName(QStringLiteral("reconnectConsoleButton"));
    m_reconnectButton->setToolTip(QStringLiteral("重新连接客户机画面"));
    connect(m_reconnectButton, &QPushButton::clicked, this, [this] { connectConsole(m_consolePort); });
    m_shareText = new QCheckBox(QStringLiteral("双向剪贴板"), page);
    m_shareText->setObjectName(QStringLiteral("shareClipboard"));
    m_shareText->hide();
    bar->addWidget(m_shareText);
    connect(m_shareText, &QCheckBox::toggled, this, [this](bool enabled) {
        if (auto *session = selectedSession()) session->clipboard().enable(enabled);
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (index != 1) m_shareText->setChecked(false);
    });
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        if (m_receivingText || !m_shareText->isChecked() || !m_console->isConnected()) return;
        auto *session = selectedSession();
        const auto *data = QApplication::clipboard()->mimeData();
        if (!session || !data || !data->hasText() || data->hasUrls() || data->hasImage()) return;
        const QString text = data->text();
        if (!text.isEmpty() && !session->clipboard().sendText(text))
            QToolTip::showText(m_shareText->mapToGlobal(QPoint()), QStringLiteral("文本未同步，请检查连接和 16 KiB 长度限制。"), m_shareText);
    });
    bar->addWidget(m_reconnectButton);
    layout->addLayout(bar);

    auto *frame = new QFrame(page);
    frame->setObjectName(QStringLiteral("consoleFrame"));
    auto *frameLayout = new QVBoxLayout(frame);
    frameLayout->setContentsMargins(3, 3, 3, 3);
    m_console = new VmConsole(frame);
    m_console->setObjectName(QStringLiteral("vmConsole"));
#ifdef Q_OS_WIN
    auto *record = new QPushButton(QStringLiteral("录制 H.264"), page);
    record->setObjectName(QStringLiteral("recordH264"));
    record->setToolTip(QStringLiteral("AMD AMF 硬件编码，无音频。配套编码器可直接读取 D3D11 纹理。改变分辨率会结束当前片段。"));
    auto *encoder = new H264Recorder(m_console);
    auto updateRecording = [record, encoder, this] {
        record->setEnabled((m_console->isConnected() || encoder->busy()) && !encoder->stopping());
        record->setText(encoder->stopping() ? QStringLiteral("正在保存…")
            : encoder->direct() ? QStringLiteral("停止录制 · D3D11 / AMF")
            : encoder->busy() ? QStringLiteral("停止录制") : QStringLiteral("录制 H.264"));
    };
    connect(encoder, &H264Recorder::changed, this, updateRecording);
    connect(m_console, &VmConsole::connectedChanged, this, updateRecording);
    connect(encoder, &H264Recorder::completed, this, [this, record](const QString &path, const QString &error) {
        if (!error.isEmpty()) QMessageBox::warning(this, QStringLiteral("H.264 录制"), error + "\n" + path);
        else QToolTip::showText(record->mapToGlobal(QPoint()), QStringLiteral("已保存至 %1").arg(path), record);
    });
    connect(record, &QPushButton::clicked, this, [this, encoder] {
        if (encoder->busy()) { encoder->stop(); return; }
        const QString name = QDateTime::currentDateTime().toString("'Workbench-'yyyyMMdd-HHmmss'.mp4'");
        const auto file = QFileDialog::getSaveFileName(this, QStringLiteral("保存 H.264 画面"),
            QDir(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)).filePath(name),
            QStringLiteral("MP4 视频 (*.mp4);;H.264 裸码流 (*.h264)"));
        if (!file.isEmpty()) encoder->start(file);
    });
    bar->insertWidget(bar->count() - 1, record);
    updateRecording();
#endif
    connect(m_console, &VmConsole::transportChanged, this, &MainWindow::updateConsoleStatus);
    frameLayout->addWidget(m_console, 1);
    layout->addWidget(frame, 1);
    layout->addWidget(label(QStringLiteral("点击画面向客户机发送键盘和鼠标输入，点击工具栏返回管理界面。"),
                            QStringLiteral("muted"), page));
    connect(m_console, &VmConsole::connectedChanged, this, [this](bool connected) {
        m_consoleConnecting = false;
        if (connected) {
            m_consoleError.clear();
        }
        updateConsoleStatus();
    });
    connect(m_console, &VmConsole::connectionError, this, [this](const QString &message) {
        if (m_consolePort != 0) {
            m_consoleConnecting = false;
            m_consoleError = message;
            updateConsoleStatus();
        }
    });
    return page;
}

QWidget *MainWindow::buildLogs(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 11, 0, 0);
    layout->setSpacing(7);
    auto *bar = new QHBoxLayout;
    m_logSearch = new QLineEdit(page);
    m_logSearch->setObjectName(QStringLiteral("logSearch"));
    m_logSearch->setPlaceholderText(QStringLiteral("查找日志"));
    m_logSearch->setClearButtonEnabled(true);
    connect(m_logSearch, &QLineEdit::returnPressed, this, &MainWindow::findLog);
    bar->addWidget(m_logSearch, 1);
    auto *find = new QPushButton(QStringLiteral("查找下一个"), page);
    connect(find, &QPushButton::clicked, this, &MainWindow::findLog);
    bar->addWidget(find);
    auto *copy = new QPushButton(QStringLiteral("复制"), page);
    copy->setObjectName(QStringLiteral("copyLogButton"));
    connect(copy, &QPushButton::clicked, this, [this] {
        if (m_log->textCursor().hasSelection()) {
            m_log->copy();
        } else {
            QApplication::clipboard()->setText(m_log->toPlainText());
        }
    });
    bar->addWidget(copy);
    auto *save = new QPushButton(QStringLiteral("导出…"), page);
    save->setObjectName(QStringLiteral("exportLogButton"));
    connect(save, &QPushButton::clicked, this, &MainWindow::exportLog);
    bar->addWidget(save);
    layout->addLayout(bar);
    m_log = new QPlainTextEdit(page);
    m_log->setObjectName(QStringLiteral("sessionLog"));
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setReadOnly(true);
    m_log->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_log->setMaximumBlockCount(4000);
    m_log->setPlaceholderText(QStringLiteral("此虚拟机尚无运行日志。"));
    layout->addWidget(m_log, 1);
    return page;
}

QWidget *MainWindow::buildEmptyState(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(28, 25, 28, 25);
    pageLayout->addStretch();
    auto *card = new QFrame(page);
    card->setObjectName(QStringLiteral("emptyCard"));
    card->setMinimumWidth(450);
    auto *contents = new QVBoxLayout(card);
    contents->setContentsMargins(34, 28, 34, 30);
    contents->setSpacing(9);
    auto *image = label({}, QStringLiteral("emptyIcon"), card);
    image->setAlignment(Qt::AlignCenter);
    image->setFixedSize(64, 64);
    image->setPixmap(icon(Symbol::Screen, QColor("#0d766a")).pixmap(QSize(36, 36)));
    contents->addWidget(image, 0, Qt::AlignHCenter);
    const bool readable = m_storeError.isEmpty();
    contents->addWidget(label(readable ? QStringLiteral("虚拟机库为空") : QStringLiteral("无法读取虚拟机库"),
                              QStringLiteral("emptyTitle"), card), 0,
                        Qt::AlignHCenter);
    auto *description = label(readable ? QStringLiteral("创建虚拟机，或导入已有 QEMU 磁盘。")
                                       : QStringLiteral("请检查状态栏中的配置库错误，再重新打开应用。"),
                              QStringLiteral("muted"), card);
    contents->addWidget(description, 0, Qt::AlignHCenter);
    contents->addSpacing(7);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    m_emptyCreate = new QPushButton(icon(Symbol::Add, Qt::white), m_createAction->text(), card);
    m_emptyCreate->setObjectName(QStringLiteral("createVmButton"));
    connect(m_emptyCreate, &QPushButton::clicked, m_createAction, &QAction::trigger);
    connect(m_createAction, &QAction::changed, m_emptyCreate, [this] {
        m_emptyCreate->setEnabled(m_createAction->isEnabled());
    });
    buttons->addWidget(m_emptyCreate);
    auto *import = new QPushButton(icon(Symbol::Import), QStringLiteral("导入磁盘"), card);
    import->setObjectName(QStringLiteral("emptyImportVmButton"));
    connect(import, &QPushButton::clicked, m_importDiskAction, &QAction::trigger);
    connect(m_importDiskAction, &QAction::changed, import, [this, import] {
        import->setEnabled(m_importDiskAction->isEnabled());
    });
    buttons->addWidget(import);
    buttons->addStretch();
    contents->addLayout(buttons);
    pageLayout->addWidget(card, 0, Qt::AlignHCenter);
    pageLayout->addStretch();
    return page;
}

const VmProfile *MainWindow::selectedProfile() const
{
    for (const auto &profile : m_profiles) {
        if (profile.id == m_selectedId) {
            return &profile;
        }
    }
    return nullptr;
}

VmSession *MainWindow::selectedSession() const
{
    return m_sessions.value(m_selectedId);
}

VmSession *MainWindow::sessionFor(const QString &id)
{
    if (auto *existing = m_sessions.value(id)) {
        return existing;
    }
    auto *session = new VmSession(this);
    m_sessions.insert(id, session);
    connect(session, &VmSession::logAppended, this, [this, id](const QString &text) {
        if (id == m_selectedId) {
            appendLog(text);
        }
    });
    connect(&session->clipboard(), &ClipboardChannel::textReceived, this,
            [this, id](const QString &text) {
        if (id != m_selectedId || !m_shareText->isChecked() || !m_console->isConnected()) return;
        m_receivingText = true;
        QApplication::clipboard()->setText(text);
        m_receivingText = false;
    });
    connect(session, &VmSession::changed, this, [this, id] {
        updateLibraryItem(id);
        if (id == m_selectedId) {
            refreshSelected();
        }
        if (m_exitWhenStopped && !hasActiveSessions()) {
            QTimer::singleShot(0, this, [this] {
                if (m_exitWhenStopped && !hasActiveSessions()) {
                    close();
                }
            });
        }
    });
    return session;
}

void MainWindow::refreshLibrary(const QString &selection)
{
    const QString prefer = selection.isEmpty() ? m_selectedId : selection;
    {
        const QSignalBlocker block(m_library);
        m_libraryItems.clear();
        m_library->clear();
        for (const auto &profile : m_profiles) {
            auto *item = new QListWidgetItem(profile.name, m_library);
            item->setData(ProfileIdRole, profile.id);
            item->setData(ProfileNameRole, profile.name);
            m_libraryItems.insert(profile.id, item);
            updateLibraryItem(profile.id);
        }
        auto *item = m_libraryItems.value(prefer, m_library->item(0));
        m_library->setCurrentItem(item);
    }
    m_libraryCount->setText(QStringLiteral("%1 台虚拟机").arg(m_profiles.size()));
    changeSelection();
}

void MainWindow::updateLibraryItem(const QString &id)
{
    auto *item = m_libraryItems.value(id);
    if (!item) {
        return;
    }
    const auto *session = m_sessions.value(id);
    const auto state = session ? session->state() : VmSession::State::Stopped;
    const QString accessibleText = QStringLiteral("%1 · %2").arg(item->text(), stateLabel(state).text);
    item->setData(ProfileStateRole, int(state));
    item->setData(Qt::AccessibleTextRole, accessibleText);
    item->setToolTip(accessibleText.toHtmlEscaped());
}

void MainWindow::changeSelection()
{
    const auto *item = m_library->currentItem();
    const QString next = item ? item->data(ProfileIdRole).toString() : QString();
    if (next != m_selectedId) {
        m_shareText->setChecked(false);
        m_selectedId = next;
        connectConsole(0);
        auto *session = m_selectedId.isEmpty() ? nullptr : sessionFor(m_selectedId);
        m_log->setPlainText(session ? session->log() : QString());
        m_log->moveCursor(QTextCursor::End);
    }
    refreshSelected();
}

void MainWindow::refreshSelected()
{
    const auto *profile = selectedProfile();
    auto *session = selectedSession();
    const auto state = session ? session->state() : VmSession::State::Stopped;
    const bool active = session && session->isActive();
    const bool available = m_storeError.isEmpty();
    const auto theme = stateLabel(state);
    const auto can = [session](const char *command) {
        return session && session->canExecute(QString::fromLatin1(command));
    };

    m_workspace->setCurrentWidget(profile ? m_vmPage : m_emptyPage);
    m_createAction->setEnabled(available);
    m_importDiskAction->setEnabled(available);
    m_importProfilesAction->setEnabled(available);
    m_editAction->setEnabled(available && profile && !active);
    m_editAction->setToolTip(active ? QStringLiteral("停止虚拟机后可编辑设置") : QStringLiteral("虚拟机设置（Ctrl+,）"));
    m_duplicateAction->setEnabled(available && profile);
    m_removeAction->setEnabled(available && profile && !active);
    m_startAction->setEnabled(profile && !active && !m_exitWhenStopped);
    m_pauseAction->setEnabled(state == VmSession::State::Running && can("stop"));
    m_resumeAction->setEnabled(state == VmSession::State::Paused && can("cont"));
    m_shutdownAction->setEnabled((state == VmSession::State::Running || state == VmSession::State::Paused)
                                  && can("system_powerdown"));
    m_resetAction->setEnabled((state == VmSession::State::Running || state == VmSession::State::Paused)
                               && can("system_reset"));
    m_forceAction->setEnabled(active);
    m_consoleAction->setEnabled(profile != nullptr);
    m_cancelExitButton->setVisible(m_exitWhenStopped);
    if (!available) {
        m_footer->setText(QStringLiteral("配置库无法读取  ·  %1").arg(m_storeError));
    } else if (m_exitWhenStopped) {
        m_footer->setText(QStringLiteral("等待所有虚拟机关机后退出"));
    } else if (profile) {
        const qint64 pid = session ? session->pid() : 0;
        m_footer->setText(pid > 0
                              ? QStringLiteral("%1  ·  %2  ·  QEMU PID %3").arg(profile->name, theme.text).arg(pid)
                              : QStringLiteral("%1  ·  %2").arg(profile->name, theme.text));
    } else {
        m_footer->setText(QStringLiteral("配置库  ·  %1").arg(QDir::toNativeSeparators(m_store.filePath())));
    }
    m_footer->setToolTip(QDir::toNativeSeparators(m_store.filePath()).toHtmlEscaped());
    if (!profile || !session) {
        updateConsoleStatus();
        return;
    }

    const QString graphics = profile->venusEnabled && profile->venusInstallDisplay ? QStringLiteral("标准 VGA · 安装模式") :
                             profile->windowsVenus ? QStringLiteral("VirtIO GPU / Windows Venus（实验）") :
                             profile->venusEnabled ? QStringLiteral("vgpu3d / Venus") :
                             profile->vulkanEnabled ? QStringLiteral("Vulkan / gfxstream") : QStringLiteral("标准 VGA");
    const QString accelerator = profile->accelerator.toUpper();
    m_title->setText(profile->name);
    m_title->setToolTip(profile->name.toHtmlEscaped());
    m_subtitle->setText(QStringLiteral("QEMU x86-64  ·  %1  ·  %2").arg(accelerator, graphics));
    m_state->setText(theme.text);
    const QString badge = QStringLiteral("background: %1; color: %2; border-radius: 10px; "
                                         "padding: 4px 10px; font-weight: 650;")
                              .arg(theme.background.name(), theme.color.name());
    if (m_state->styleSheet() != badge) {
        m_state->setStyleSheet(badge);
    }

    QString statusDetail;
    if (state == VmSession::State::Running) {
        statusDetail = session->isControlReady()
                           ? QStringLiteral("客户机正在运行，可在控制台操作。")
                           : QStringLiteral("QEMU 进程仍在运行，正在等待控制服务。");
    } else if (state == VmSession::State::Paused) {
        statusDetail = QStringLiteral("客户机执行已暂停，可从电源工具栏恢复。");
    } else if (state == VmSession::State::ShuttingDown) {
        statusDetail = QStringLiteral("正在等待客户机关闭。");
    } else if (state == VmSession::State::Preparing) {
        statusDetail = QStringLiteral("正在检查或创建 QCOW2 磁盘。");
    } else if (state == VmSession::State::Starting) {
        statusDetail = QStringLiteral("正在等待 QEMU 进程和 QMP 控制服务。");
    } else if (state == VmSession::State::Error) {
        statusDetail = QStringLiteral("会话未能正常完成，可在日志中查看详情。");
    } else {
        statusDetail = QStringLiteral("启动后可在控制台查看客户机画面。");
    }
    m_statusDetail->setText(statusDetail);

    m_resourceSummary->setText(QStringLiteral("%1 vCPU  ·  %2").arg(profile->cpuCount).arg(memoryLabel(profile->memoryMiB)));
    m_diskSummary->setText(!QFileInfo::exists(profile->diskImage) && profile->baseImage.isEmpty()
                               ? QStringLiteral("QCOW2  ·  %1 GiB").arg(profile->diskGiB)
                               : QStringLiteral("QCOW2"));
    m_displaySummary->setText(graphics);
    QString network = profile->networkEnabled ? QStringLiteral("用户模式 NAT") : QStringLiteral("网络已关闭");
    if (profile->hostSshPort > 0 && profile->networkEnabled) {
        network += QStringLiteral("  ·  SSH 127.0.0.1:%1").arg(profile->hostSshPort);
    }
    m_hardwareValue->setText(QStringLiteral("%1  ·  %2 磁盘接口  ·  %3")
                                 .arg(accelerator,
                                      profile->diskBus == QStringLiteral("ide") ? QStringLiteral("IDE") : QStringLiteral("VirtIO"),
                                      network));
    m_storageValue->setText(QDir::toNativeSeparators(profile->diskImage));
    m_controlValue->setText(session->isControlReady()
                                ? QStringLiteral("已连接")
                                : (active ? QStringLiteral("尚未连接，电源控制暂不可用") : QStringLiteral("未连接")));
    if (profile->venusEnabled && profile->venusInstallDisplay) {
        m_backendValue->setText(QStringLiteral("标准 VGA"));
        m_guestEvidence->setText(QStringLiteral("关机并切回 Venus 后验证"));
    } else if (profile->windowsVenus) {
        m_backendValue->setText(QStringLiteral("Windows Venus · 单卡"));
        m_guestEvidence->setText(QStringLiteral("在 Windows 来宾内验证 vgpu3d WDDM"));
    } else if (profile->venusEnabled) {
        m_backendValue->setText(QStringLiteral("已配置 Venus · %1").arg(profile->renderNode));
        m_guestEvidence->setText(QStringLiteral("待在 Windows 来宾验证 WDDM 和 GPU 负载"));
    } else {
        m_backendValue->setText(!profile->vulkanEnabled
                                    ? QStringLiteral("未启用")
                                    : (session->backendReady() ? QStringLiteral("已检测到宿主初始化")
                                                               : (active ? QStringLiteral("等待初始化日志") : QStringLiteral("未初始化"))));
        const auto &run = session->diagnostics().vulkan();
        auto evidence = run.value("summary").toString(profile->vulkanEnabled ?
                          QStringLiteral("可在诊断页验证客户机计算和宿主 GPU 活动") : QStringLiteral("未启用"));
        if (!active && !run.isEmpty()) {
            evidence = QStringLiteral("上次会话 · %1").arg(evidence);
        }
        m_guestEvidence->setText(evidence);
    }
    m_diagnosticsPage->display(*profile, session);
    const auto error = session->lastError();
    m_sessionError->setText(error);
    m_sessionError->setVisible(!error.isEmpty());
    if (m_consolePort != session->consolePort()) {
        connectConsole(session->consolePort());
    } else {
        updateConsoleStatus();
    }
}

void MainWindow::connectConsole(quint16 port)
{
    m_consolePort = 0;
    m_consoleConnecting = false;
    m_consoleError.clear();
    m_console->disconnectFromHost();
    m_consolePort = port;
    if (port != 0) {
        m_consoleConnecting = true;
        const auto *profile = selectedProfile();
        auto *session = selectedSession();
        m_console->connectToLocalHost(port, profile && !profile->windowsVenus && profile->windowsSharedConsole,
                                      profile && profile->windowsGpuConsole,
                                      session ? session->desktopViewId() : QByteArray());
    }
    updateConsoleStatus();
}

void MainWindow::updateConsoleStatus()
{
    const auto *profile = selectedProfile();
    auto *active = selectedSession();
    bool clip = profile && profile->windowsClipboard;
    bool ready = clip && active && active->clipboard().ready() && m_console->isConnected();
    if (!ready) m_shareText->setChecked(false);
    m_shareText->setVisible(clip);
    m_shareText->setEnabled(ready);
    m_shareText->setText(ready ? QStringLiteral("双向剪贴板") : QStringLiteral("等待剪贴板工具"));
    m_shareText->setToolTip(ready
        ? QStringLiteral("开启后双方新复制的文本会覆盖另一端剪贴板。切换页面即停止。")
        : QStringLiteral("在 Windows 来宾的 EVQTOOLS 光盘运行 Clipboard.exe。"));
    m_reconnectButton->setEnabled(m_consolePort != 0);
    m_consoleAddress->setText(m_consolePort ? QStringLiteral("127.0.0.1:%1").arg(m_consolePort) : QString());
    if (m_console->isConnected()) {
        m_consoleStatus->setText(m_console->usingGpuFrames() && profile && profile->windowsVenus
            ? QStringLiteral("DWM 桌面 · D3D11 共享纹理 · VNC 输入")
            : m_console->usingGpuFrames()
            ? QStringLiteral("本地 VNC 控制台已连接 · D3D11 共享纹理")
            : m_console->usingSharedFrames()
            ? QStringLiteral("本地 VNC 控制台已连接 · 共享内存画面")
            : QStringLiteral("本地 VNC 控制台已连接 · RFB Raw"));
    } else if (!m_consoleError.isEmpty()) {
        m_consoleStatus->setText(QStringLiteral("连接失败，可重试。%1").arg(m_consoleError));
    } else if (m_consoleConnecting) {
        m_consoleStatus->setText(QStringLiteral("正在连接本地 VNC…"));
    } else if (m_consolePort != 0) {
        m_consoleStatus->setText(QStringLiteral("连接已断开，可手动重连。"));
    } else if (auto *session = selectedSession(); session && session->isActive()) {
        m_consoleStatus->setText(session->isControlReady()
                                     ? QStringLiteral("等待 QEMU 返回本地 VNC 地址，可从日志查看启动状态。")
                                     : QStringLiteral("等待 QEMU 控制服务提供本地 VNC 地址。"));
    } else {
        m_consoleStatus->setText(QStringLiteral("启动虚拟机后可连接控制台。"));
    }
}

void MainWindow::appendLog(const QString &text)
{
    const auto visibleCursor = m_log->textCursor();
    const bool following = !visibleCursor.hasSelection() && visibleCursor.atEnd();
    QTextCursor tail(m_log->document());
    tail.movePosition(QTextCursor::End);
    tail.insertText(text);
    if (following) {
        m_log->setTextCursor(tail);
        m_log->ensureCursorVisible();
    }
}

void MainWindow::showCommand()
{
    const auto *profile = selectedProfile();
    if (!profile) {
        return;
    }
    auto arguments = buildVmArguments(*profile, 0);
    for (auto &arg : arguments) {
        if (arg.contains(QStringLiteral("guestfwd=tcp:10.0.2.100:48621-")))
            arg.replace(QStringLiteral("tcp:127.0.0.1:0"), QStringLiteral("tcp:127.0.0.1:<剪贴板端口>"));
    }
    const auto qmp = arguments.indexOf(QStringLiteral("-qmp"));
    if (qmp != -1 && qmp + 1 < arguments.size()) {
        arguments[qmp + 1].replace(QStringLiteral(":0,"), QStringLiteral(":<临时端口>,"));
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("QEMU 启动参数"));
    dialog.resize(720, 280);
    auto *layout = new QVBoxLayout(&dialog);
    auto *explanation = label(QStringLiteral("实际启动命令与分配的 QMP 端口可在运行日志中查看。"),
                              QStringLiteral("muted"), &dialog);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    const auto command = commandSummary(vmQemuBinary(*profile), arguments);
    auto *preview = new QPlainTextEdit(command, &dialog);
    preview->setObjectName(QStringLiteral("qemuCommandPreview"));
    preview->setReadOnly(true);
    layout->addWidget(preview, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    buttons->button(QDialogButtonBox::Close)->setText(QStringLiteral("关闭"));
    auto *copy = buttons->addButton(QStringLiteral("复制"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, &dialog, [command] { QApplication::clipboard()->setText(command); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void MainWindow::findLog()
{
    const auto query = m_logSearch->text();
    if (query.isEmpty()) {
        return;
    }
    const auto original = m_log->textCursor();
    if (!m_log->find(query)) {
        m_log->moveCursor(QTextCursor::Start);
        if (!m_log->find(query)) {
            m_log->setTextCursor(original);
            QToolTip::showText(m_logSearch->mapToGlobal(m_logSearch->rect().bottomLeft()),
                               QStringLiteral("没有找到匹配的日志。"), m_logSearch);
            return;
        }
    }
    m_log->setFocus();
}

void MainWindow::exportLog()
{
    const auto *session = selectedSession();
    if (!session) {
        return;
    }
    const auto data = session->log().toUtf8();
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出 QEMU 会话日志"),
                                                   QStringLiteral("qemu-session.log"),
                                                   QStringLiteral("日志文件 (*.log);;文本文件 (*.txt)"));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        QMessageBox::warning(this, QStringLiteral("无法导出日志"), file.errorString());
    }
}

QString MainWindow::uniqueName(const QString &suggestion) const
{
    const auto exists = [this](const QString &name) {
        return std::any_of(m_profiles.cbegin(), m_profiles.cend(), [&name](const VmProfile &profile) {
            return profile.name.compare(name, Qt::CaseInsensitive) == 0;
        });
    };
    QString candidate = suggestion;
    for (int suffix = 2; exists(candidate); ++suffix) {
        candidate = QStringLiteral("%1 %2").arg(suggestion).arg(suffix);
    }
    return candidate;
}

QString MainWindow::newDiskPath(const QString &id) const
{
    return QDir(QFileInfo(m_store.filePath()).absolutePath())
        .filePath(QStringLiteral("disks/%1.qcow2").arg(id));
}

bool MainWindow::saveProfiles(const QVector<VmProfile> &profiles, const QString &selection)
{
    if (!m_storeError.isEmpty()) {
        return false;
    }
    QString error;
    if (!m_store.save(profiles, &error)) {
        QMessageBox dialog(QMessageBox::Critical, QStringLiteral("无法保存虚拟机库"), error,
                           QMessageBox::Ok, this);
        dialog.setTextFormat(Qt::PlainText);
        dialog.exec();
        return false;
    }
    m_profiles = profiles;
    refreshLibrary(selection);
    return true;
}

void MainWindow::createProfile()
{
    auto profile = makeVmProfile(uniqueName(QStringLiteral("新建虚拟机")));
    profile.diskImage = newDiskPath(profile.id);
    editAndSave(profile, QStringLiteral("新建虚拟机"), QStringLiteral("创建"));
}

void MainWindow::importDisk()
{
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("导入现有 QCOW2 磁盘"), {},
                                                  QStringLiteral("QCOW2 磁盘 (*.qcow2);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    auto profile = makeVmProfile(uniqueName(QFileInfo(path).completeBaseName()));
    profile.diskImage = path;
    editAndSave(profile, QStringLiteral("导入现有磁盘"), QStringLiteral("导入"));
}

void MainWindow::importProfiles()
{
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("导入 QEMU 配置库"), {},
                                                  QStringLiteral("JSON 配置文件 (*.json);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    QString error;
    const auto profiles = VmProfileStore(path).load(&error);
    if (profiles.isEmpty()) {
        QMessageBox dialog(QMessageBox::Warning, QStringLiteral("无法导入配置"),
                           error.isEmpty() ? QStringLiteral("此文件没有可导入的虚拟机。") : error,
                           QMessageBox::Ok, this);
        dialog.setTextFormat(Qt::PlainText);
        dialog.exec();
        return;
    }
    qsizetype profileIndex = 0;
    if (profiles.size() > 1) {
        QStringList names;
        for (qsizetype i = 0; i < profiles.size(); ++i) {
            names.append(QStringLiteral("%1 · %2").arg(i + 1).arg(profiles[i].name));
        }
        bool accepted = false;
        const auto choice = QInputDialog::getItem(this, QStringLiteral("选择要导入的虚拟机"),
                                                   QStringLiteral("虚拟机"), names, 0, false, &accepted);
        if (!accepted) {
            return;
        }
        profileIndex = names.indexOf(choice);
        if (profileIndex < 0) {
            return;
        }
    }
    auto profile = profiles[profileIndex];
    profile.id = makeVmProfile({}).id;
    profile.name = uniqueName(profile.name);
    editAndSave(profile, QStringLiteral("导入虚拟机配置"), QStringLiteral("导入"));
}

void MainWindow::editProfile()
{
    const auto *profile = selectedProfile();
    const auto *session = selectedSession();
    if (profile && (!session || !session->isActive())) {
        editAndSave(*profile, QStringLiteral("虚拟机设置"), QStringLiteral("保存"));
    }
}

void MainWindow::duplicateProfile()
{
    const auto *source = selectedProfile();
    if (!source) {
        return;
    }
    auto copy = *source;
    copy.id = makeVmProfile({}).id;
    copy.name = uniqueName(QStringLiteral("%1（副本）").arg(source->name));
    copy.diskImage = newDiskPath(copy.id);
    copy.uefiVars.clear();
    copy.hostSshPort = 0;
    editAndSave(copy, QStringLiteral("复制虚拟机设置"), QStringLiteral("创建副本"));
}

void MainWindow::removeProfile()
{
    const auto *profile = selectedProfile();
    const auto *session = selectedSession();
    if (!profile || (session && session->isActive())) {
        return;
    }
    const auto id = profile->id;
    QMessageBox dialog(QMessageBox::Question, QStringLiteral("移除虚拟机"),
                       QStringLiteral("从虚拟机库移除 %1？磁盘与 ISO 文件会保留。").arg(profile->name),
                       QMessageBox::NoButton, this);
    dialog.setTextFormat(Qt::PlainText);
    auto *remove = dialog.addButton(QStringLiteral("移除"), QMessageBox::DestructiveRole);
    auto *cancel = dialog.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    dialog.setDefaultButton(cancel);
    dialog.exec();
    if (dialog.clickedButton() != remove) {
        return;
    }
    auto profiles = m_profiles;
    profiles.erase(std::remove_if(profiles.begin(), profiles.end(), [&id](const VmProfile &value) {
        return value.id == id;
    }), profiles.end());
    if (saveProfiles(profiles, {})) {
        if (auto *removed = m_sessions.take(id)) {
            removed->deleteLater();
        }
    }
}

void MainWindow::editAndSave(VmProfile profile, const QString &title, const QString &submitText)
{
    VmSettingsDialog dialog(profile, title, submitText, m_profiles, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    profile = dialog.profile();
    auto profiles = m_profiles;
    auto existing = std::find_if(profiles.begin(), profiles.end(), [&profile](const VmProfile &value) {
        return value.id == profile.id;
    });
    if (existing == profiles.end()) {
        profiles.append(profile);
    } else {
        *existing = profile;
    }
    if (saveProfiles(profiles, profile.id)) {
        if (auto *session = m_sessions.value(profile.id)) {
            session->diagnostics().clear();
        }
    }
}

void MainWindow::startSelected()
{
    const auto *profile = selectedProfile();
    auto *session = selectedSession();
    if (!profile || !session || session->isActive() || m_exitWhenStopped) {
        return;
    }
    m_log->clear();
    session->start(*profile);
    if (session->isActive()) {
        m_tabs->setCurrentIndex(1);
    } else {
        m_tabs->setCurrentIndex(0);
    }
}

void MainWindow::forceStopSelected()
{
    auto *session = selectedSession();
    const auto *profile = selectedProfile();
    if (!session || !profile || !session->isActive()) {
        return;
    }
    QMessageBox dialog(QMessageBox::Warning, QStringLiteral("强制停止虚拟机"),
                       QStringLiteral("强制停止 %1？客户机未保存的数据可能会丢失。").arg(profile->name),
                       QMessageBox::NoButton, this);
    dialog.setTextFormat(Qt::PlainText);
    auto *stop = dialog.addButton(QStringLiteral("强制停止"), QMessageBox::DestructiveRole);
    auto *cancel = dialog.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    dialog.setDefaultButton(cancel);
    dialog.exec();
    if (dialog.clickedButton() == stop && session->isActive()) {
        session->forceStop();
    }
}

bool MainWindow::hasActiveSessions() const
{
    return std::any_of(m_sessions.cbegin(), m_sessions.cend(), [](const VmSession *session) {
        return session->isActive();
    });
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (!hasActiveSessions()) {
        event->accept();
        return;
    }
    event->ignore();
    if (m_exitWhenStopped) {
        return;
    }

    QStringList activeNames;
    bool canShutDown = false;
    for (const auto &profile : m_profiles) {
        const auto *session = m_sessions.value(profile.id);
        if (session && session->isActive()) {
            activeNames.append(profile.name);
            canShutDown = canShutDown || session->canExecute(QStringLiteral("system_powerdown"));
        }
    }
    QMessageBox dialog(QMessageBox::Question, QStringLiteral("虚拟机仍在运行"),
                       QStringLiteral("等待虚拟机关机后退出 QEMU Workbench。\n%1").arg(activeNames.join(QLatin1Char('\n'))),
                       QMessageBox::NoButton, this);
    dialog.setTextFormat(Qt::PlainText);
    auto *shutdown = dialog.addButton(QStringLiteral("请求关机并退出"), QMessageBox::AcceptRole);
    auto *keep = dialog.addButton(QStringLiteral("返回管理器"), QMessageBox::RejectRole);
    shutdown->setEnabled(canShutDown);
    if (!canShutDown) {
        dialog.setInformativeText(QStringLiteral("当前无法通过 QMP 请求关机，可返回管理器查看会话状态。"));
    }
    dialog.setDefaultButton(keep);
    dialog.exec();
    if (dialog.clickedButton() == shutdown) {
        m_exitWhenStopped = true;
        for (auto *session : m_sessions) {
            if (session->isActive() && session->state() != VmSession::State::ShuttingDown) {
                session->shutdown();
            }
        }
        refreshSelected();
    }
    if (!hasActiveSessions()) {
        event->accept();
    }
}

} // namespace launcher
