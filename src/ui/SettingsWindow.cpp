#include "ui/SettingsWindow.h"

#include "app/OpenUrl.h"
#include "config/ConfigStore.h"
#include "ipc/IpcProtocol.h"
#include "ui/AccountDelegate.h"
#include "ui/AccountDialogs.h"
#include "ui/SettingsStyle.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <utility>

using SettingsStyle::ActionButton;
using SettingsStyle::CardFrame;
using SettingsStyle::NavButton;
using SettingsStyle::SidebarFrame;
using SettingsStyle::StatusDot;
using SettingsStyle::StepperFrame;
using SettingsStyle::Symbol;
using SettingsStyle::WindowControlButton;
using SettingsStyle::applyCleanFont;
using SettingsStyle::continuousRoundedRect;
using SettingsStyle::deviceScale;
using SettingsStyle::icon;
using SettingsStyle::paintWindowShell;

namespace {
constexpr int kSidebarWidth = 190;
constexpr int kTitleBarHeight = 36;
constexpr int kWindowRadius = 12;
constexpr int kEdgeThickness = 6;
constexpr int kCornerSize = 12;

bool monitoringPaused(const QJsonObject &snapshot)
{
    // Older daemons used a single flag for all monitoring.
    if (!snapshot.contains("pollingPaused"))
        return snapshot.value("paused").toBool();
    return snapshot.value("pollingPaused").toBool()
        && (snapshot.value("pubsubPaused").toBool() || !snapshot.value("running").toBool());
}

class ResizeGrip final : public QWidget
{
public:
    ResizeGrip(Qt::Edges edges, QWidget *parent) : QWidget(parent), m_edges(edges)
    {
        setAttribute(Qt::WA_NoSystemBackground);
        setMouseTracking(true);
        if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge))
            setCursor(Qt::SizeFDiagCursor);
        else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge))
            setCursor(Qt::SizeBDiagCursor);
        else if (edges & (Qt::LeftEdge | Qt::RightEdge))
            setCursor(Qt::SizeHorCursor);
        else
            setCursor(Qt::SizeVerCursor);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && window()->windowHandle()) {
            window()->windowHandle()->startSystemResize(m_edges);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    Qt::Edges m_edges;
};

QLabel *label(const QString &text, QWidget *parent, bool secondary = false)
{
    auto *result = new QLabel(text, parent);
    result->setTextFormat(Qt::PlainText);
    result->setProperty("secondary", secondary);
    result->setWordWrap(true);
    QFont f = result->font();
    applyCleanFont(f);
    result->setFont(f);
    return result;
}

void setTextScale(QWidget *widget, qreal scale, QFont::Weight weight = QFont::Normal,
                  qreal letterSpacing = 0.0, bool tabularNums = false)
{
    QFont font = widget->font();
    font.setWeight(weight);
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() * scale);
    else if (font.pixelSize() > 0)
        font.setPixelSize(qRound(font.pixelSize() * scale));
    if (letterSpacing != 0.0)
        font.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    if (tabularNums)
        font.setFeature(QFont::Tag("tnum"), 1);
#else
    Q_UNUSED(tabularNums);
#endif
    applyCleanFont(font);
    widget->setFont(font);
}

void setTextColor(QLabel *lbl, QRgb color)
{
    auto palette = lbl->palette();
    palette.setColor(QPalette::WindowText, color);
    lbl->setPalette(palette);
}

QLabel *symbolLabel(Symbol symbol, QWidget *parent, int size = 17, QRgb color = SettingsStyle::muted)
{
    auto *result = new QLabel(parent);
    result->setFixedSize(size, size);
    const qreal dpr = deviceScale(parent);
    result->setPixmap(icon(symbol, color).pixmap(QSize(size, size), dpr));
    return result;
}

QPushButton *primaryAction(const QString &name, const QString &text, Symbol symbol, QWidget *parent)
{
    auto *button = new ActionButton(ActionButton::Role::Primary,
                                    icon(symbol, SettingsStyle::accentInk), text, parent);
    button->setObjectName(name);
    button->setProperty("primary", true);
    return button;
}

QVBoxLayout *pageLayout(QWidget *page, const QString &title, const QString &subtitle,
                        QWidget *action = nullptr, QWidget *secondaryAction = nullptr)
{
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(32, 8, 32, 22);
    layout->setSpacing(4);
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    auto *heading = new QLabel(title, page);
    setTextScale(heading, 1.50, QFont::DemiBold, -0.35);
    heading->setMinimumHeight(34);
    header->addWidget(heading, 1, Qt::AlignVCenter);
    if (secondaryAction)
        header->addWidget(secondaryAction, 0, Qt::AlignVCenter);
    if (action)
        header->addWidget(action, 0, Qt::AlignVCenter);
    layout->addLayout(header);

    auto *sub = label(subtitle, page, true);
    setTextScale(sub, 0.93);
    layout->addWidget(sub);
    layout->addSpacing(14);
    return layout;
}

QVBoxLayout *groupLayout(QVBoxLayout *page, CardFrame **outCard = nullptr)
{
    auto *group = new CardFrame;
    group->setObjectName(QStringLiteral("group"));
    auto *layout = new QVBoxLayout(group);
    layout->setContentsMargins(18, 3, 18, 6);
    layout->setSpacing(0);
    page->addWidget(group);
    if (outCard)
        *outCard = group;
    return layout;
}

QHBoxLayout *groupRow(QVBoxLayout *group, Symbol symbol, QWidget **outContainer = nullptr)
{
    // Optional rows own their divider so hiding a row leaves a single line.
    if (outContainer) {
        auto *wrap = new QWidget(group->parentWidget());
        auto *content = new QVBoxLayout(wrap);
        content->setContentsMargins(0, 0, 0, 0);
        content->setSpacing(0);
        group->addWidget(wrap);
        *outContainer = wrap;
        group = content;
    }
    if (outContainer || group->count()) {
        auto *dividerWrap = new QHBoxLayout;
        dividerWrap->setContentsMargins(31, 0, 0, 0);
        auto *line = new QFrame;
        line->setObjectName(QStringLiteral("divider"));
        line->setFixedHeight(1);
        dividerWrap->addWidget(line);
        group->addLayout(dividerWrap);
    }
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 14, 0, 14);
    row->setSpacing(14);
    row->addWidget(symbolLabel(symbol, group->parentWidget()));
    group->addLayout(row);
    return row;
}

QScrollArea *scrollable(QWidget *page)
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setAutoFillBackground(false);
    scroll->viewport()->setAutoFillBackground(false);
    page->setPalette(SettingsStyle::darkPalette());
    scroll->setWidget(page);
    page->setAutoFillBackground(false);
    return scroll;
}

QPixmap mutedBrandMark(const QIcon &appIcon, qreal dpr)
{
    const int size = 28;
    const qreal px = 1.0 / dpr;
    const int pixelSize = qRound(size * dpr);
    QPixmap out(pixelSize, pixelSize);
    out.setDevicePixelRatio(dpr);
    out.fill(Qt::transparent);

    QPixmap src = appIcon.pixmap(QSize(256, 256), 1.0);
    if (src.isNull())
        src = appIcon.pixmap(QSize(size, size), dpr);
    if (src.isNull())
        return out;

    QImage img = src.toImage().convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < img.height(); ++y) {
        auto *scan = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const int a = qAlpha(scan[x]);
            if (a == 0)
                continue;
            const QColor c = QColor::fromRgba(scan[x]);
            const qreal lum = 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue();
            const int r = qBound(0, qRound(c.red() * 0.34 + lum * 0.66 * 0.96), 255);
            const int g = qBound(0, qRound(c.green() * 0.34 + lum * 0.66 * 1.02), 255);
            const int b = qBound(0, qRound(c.blue() * 0.32 + lum * 0.68 * 0.72), 255);
            scan[x] = qRgba(r, g, b, a);
        }
    }
    const QImage scaled = img.scaled(pixelSize, pixelSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QPainter painter(&out);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QRectF bounds(0.0, 0.0, size, size);
    const qreal radius = 6.5;
    const QPainterPath clip = continuousRoundedRect(bounds, radius);

    painter.save();
    painter.setClipPath(clip, Qt::IntersectClip);
    painter.drawImage(bounds, scaled);
    painter.fillPath(clip.subtracted(clip.translated(0.0, px)), QColor(255, 255, 245, 42));
    painter.fillPath(clip.subtracted(clip.translated(0.0, -px)), QColor(0, 0, 0, 48));
    painter.restore();

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(8, 12, 6, 130), px));
    painter.drawPath(continuousRoundedRect(bounds.adjusted(px * 0.5, px * 0.5, -px * 0.5, -px * 0.5),
                                           qMax<qreal>(0.0, radius - px * 0.5)));
    return out;
}

QWidget *emptyMailEmblem(QWidget *parent)
{
    class Emblem final : public QWidget {
    public:
        explicit Emblem(QWidget *p) : QWidget(p) { setFixedSize(56, 56); }

    protected:
        void paintEvent(QPaintEvent *) override
        {
            QPainter p(this);
            const qreal dpr = deviceScale(this);
            const qreal px = 1.0 / dpr;
            SettingsStyle::SurfaceSpec spec;
            spec.top = QColor(0x262522);
            spec.bottom = QColor(0x201f1c);
            spec.outerBorder = QColor(8, 8, 7, 138);
            spec.topHighlightAlpha = 22;
            spec.bottomShadeAlpha = 44;
            spec.shadowAlpha = 44;
            SettingsStyle::paintSurface(p, QRectF(rect()).adjusted(px * 2.0, px * 2.0, -px * 2.0, -px * 4.0),
                                        14.5, spec);
            const QPixmap glyph = icon(Symbol::Mail, SettingsStyle::accent).pixmap(QSize(24, 24), dpr);
            p.drawPixmap(QPointF((width() - 24.0) / 2.0, (height() - 26.0) / 2.0), glyph);
        }
    };
    return new Emblem(parent);
}

QString formatEpoch(qint64 seconds)
{
    if (seconds <= 0) {
        return QStringLiteral("Never");
    }
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(seconds), QLocale::ShortFormat);
}

QString intervalDescription(int minutes)
{
    if (minutes % 60 == 0) {
        const int hours = minutes / 60;
        return hours == 1 ? QStringLiteral("1 hour") : QStringLiteral("%1 hours").arg(hours);
    }
    if (minutes > 60) {
        return QStringLiteral("%1 min (%2 h %3 min)")
            .arg(minutes)
            .arg(minutes / 60)
            .arg(minutes % 60);
    }
    return QStringLiteral("%1 minutes").arg(minutes);
}
} // namespace

SettingsWindow::SettingsWindow(QWidget *parent)
    : QWidget(parent)
{
    setWindowTitle(QStringLiteral("khat Settings"));
    setWindowIcon(QApplication::windowIcon());
    if (!parent)
        setupWindowChrome();
    setMinimumSize(620, 460);
    resize(850, 610);
    setPalette(SettingsStyle::darkPalette());
    setStyleSheet(SettingsStyle::styleSheet());
    QFont f = font();
    applyCleanFont(f);
    setFont(f);
    buildUi();
    installCloseShortcut();
    connect(this, &SettingsWindow::addAccountRequested, this, [this] {
        emit commandRequested({{"action", "add"}});
    });
    connect(this, &SettingsWindow::reauthorizeAccountRequested, this,
            [this](const QString &id) {
        emit commandRequested({{"action", "reauthorize"}, {"id", id}});
    });
    refreshStatus();
}

void SettingsWindow::setupWindowChrome()
{
    m_frameless = true;
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowMinimizeButtonHint
                   | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
}

void SettingsWindow::installCloseShortcut()
{
    auto *action = new QAction(this);
    action->setObjectName(QStringLiteral("closeSettingsAction"));
    action->setShortcuts({QKeySequence(QKeySequence::Quit), QKeySequence(QKeySequence::Close)});
    action->setToolTip(QStringLiteral("Close Settings and keep checking mail"));
    connect(action, &QAction::triggered, this, &QWidget::close);
    addAction(action);

    if (m_frameless) {
        auto *menuAction = new QAction(this);
        menuAction->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Space));
        connect(menuAction, &QAction::triggered, this, [this] {
            showWindowMenu(mapToGlobal(QPoint(18, 38)));
        });
        addAction(menuAction);
    }
}

void SettingsWindow::closeEvent(QCloseEvent *event)
{
    QWidget::closeEvent(event);
    if (event->isAccepted())
        emit closed();
}

void SettingsWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const bool maximized = isMaximized() || isFullScreen();
    const qreal radius = (m_frameless && !maximized) ? kWindowRadius : 0.0;
    paintWindowShell(painter, QRectF(rect()), radius, kSidebarWidth, m_windowActive);
}

void SettingsWindow::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateResizeGrips();
    updateAccountLayout();
}

void SettingsWindow::updateAccountLayout()
{
    if (!m_accountActions || !m_accounts || m_accounts->isHidden())
        return;
    const int required = m_accountActions->itemAt(0)->sizeHint().width()
        + m_accountActions->itemAt(1)->sizeHint().width() + m_accountActions->spacing();
    // Leave room for page margins and a vertical scroll bar.
    const bool wide = width() - kSidebarWidth - 80 >= required;
    m_accountActions->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    m_accountActions->setStretch(1, wide ? 1 : 0);
}

void SettingsWindow::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange) {
        const bool maximized = isMaximized() || isFullScreen();
        if (auto *maxBtn = static_cast<WindowControlButton *>(m_maxButton))
            maxBtn->setMaximized(maximized);
        updateResizeGrips();
        update();
    } else if (event->type() == QEvent::ActivationChange) {
        m_windowActive = isActiveWindow();
        for (auto *btn : findChildren<QPushButton *>()) {
            if (auto *ctrl = dynamic_cast<WindowControlButton *>(btn))
                ctrl->setWindowActive(m_windowActive);
        }
        update();
    }
}

void SettingsWindow::updateResizeGrips()
{
    if (!m_frameless || m_resizeGrips.size() != 8)
        return;
    const bool show = !(isMaximized() || isFullScreen());
    const int w = width();
    const int h = height();
    const QRect rects[8] = {
        {kCornerSize, 0, qMax(0, w - 2 * kCornerSize), kEdgeThickness},
        {kCornerSize, h - kEdgeThickness, qMax(0, w - 2 * kCornerSize), kEdgeThickness},
        {0, kCornerSize, kEdgeThickness, qMax(0, h - 2 * kCornerSize)},
        {w - kEdgeThickness, kCornerSize, kEdgeThickness, qMax(0, h - 2 * kCornerSize)},
        {0, 0, kCornerSize, kCornerSize},
        {w - kCornerSize, 0, kCornerSize, kCornerSize},
        {0, h - kCornerSize, kCornerSize, kCornerSize},
        {w - kCornerSize, h - kCornerSize, kCornerSize, kCornerSize},
    };
    for (int i = 0; i < 8; ++i) {
        m_resizeGrips[i]->setGeometry(rects[i]);
        m_resizeGrips[i]->setVisible(show);
        if (show)
            m_resizeGrips[i]->raise();
    }
}

void SettingsWindow::showWindowMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    menu.setPalette(SettingsStyle::darkPalette());
    menu.setStyleSheet(SettingsStyle::styleSheet());
    const bool maximized = isMaximized() || isFullScreen();
    connect(menu.addAction(QStringLiteral("Minimize")), &QAction::triggered, this, &QWidget::showMinimized);
    connect(menu.addAction(maximized ? QStringLiteral("Restore") : QStringLiteral("Maximize")),
            &QAction::triggered, this, [this, maximized] {
        maximized ? showNormal() : showMaximized();
    });
    connect(menu.addAction(QStringLiteral("Move")), &QAction::triggered, this, [this] {
        if (windowHandle())
            windowHandle()->startSystemMove();
    });
    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("Close")), &QAction::triggered, this, &QWidget::close);
    menu.exec(globalPos);
}

bool SettingsWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_frameless && (watched == m_titleBar || watched == m_sidebar)) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            const bool inDragZone = watched == m_titleBar || me->position().y() < 56.0;
            if (!inDragZone)
                return false;
            if (me->button() == Qt::LeftButton && windowHandle()) {
                windowHandle()->startSystemMove();
                return true;
            }
            if (me->button() == Qt::RightButton) {
                showWindowMenu(me->globalPosition().toPoint());
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonDblClick) {
            auto *me = static_cast<QMouseEvent *>(event);
            const bool inDragZone = watched == m_titleBar || me->position().y() < 56.0;
            if (inDragZone && me->button() == Qt::LeftButton) {
                (isMaximized() || isFullScreen()) ? showNormal() : showMaximized();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SettingsWindow::buildUi()
{
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *sidebar = new SidebarFrame(this);
    m_sidebar = sidebar;
    sidebar->setObjectName(QStringLiteral("sidebar"));
    sidebar->setFixedWidth(kSidebarWidth);
    if (m_frameless)
        sidebar->installEventFilter(this);

    auto *navigation = new QVBoxLayout(sidebar);
    navigation->setContentsMargins(12, 18, 13, 18);
    navigation->setSpacing(3);

    auto *brand = new QHBoxLayout;
    brand->setContentsMargins(11, 0, 0, 0);
    brand->setSpacing(9);
    auto *logo = new QLabel(sidebar);
    logo->setFixedSize(28, 28);
    logo->setPixmap(mutedBrandMark(windowIcon(), deviceScale(this)));
    brand->addWidget(logo, 0, Qt::AlignVCenter);
    auto *name = new QLabel(QStringLiteral("khat"), sidebar);
    setTextScale(name, 1.30, QFont::DemiBold, -0.3);
    brand->addWidget(name, 1, Qt::AlignVCenter);
    navigation->addLayout(brand);
    navigation->addSpacing(22);

    auto *pages = new QStackedWidget(this);
    auto *buttons = new QButtonGroup(sidebar);
    auto addSection = [&](const QString &title, Symbol symbol) {
        auto *button = new NavButton(symbol, title, sidebar);
        buttons->addButton(button, buttons->buttons().size());
        navigation->addWidget(button);
    };
    addSection(QStringLiteral("Accounts"), Symbol::Account);
    addSection(QStringLiteral("Notifications"), Symbol::Bell);
    addSection(QStringLiteral("Status"), Symbol::Activity);
    addSection(QStringLiteral("System"), Symbol::Sliders);
    buttons->button(0)->setChecked(true);
    navigation->addStretch();

    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(12, 0, 6, 0);
    statusRow->setSpacing(8);
    auto *dot = new StatusDot(sidebar);
    dot->setObjectName(QStringLiteral("networkDot"));
    statusRow->addWidget(dot, 0, Qt::AlignVCenter);
    m_networkState = label({}, sidebar);
    m_networkState->setObjectName(QStringLiteral("networkState"));
    setTextScale(m_networkState, 0.89, QFont::Medium);
    statusRow->addWidget(m_networkState, 1, Qt::AlignVCenter);
    navigation->addLayout(statusRow);

    auto *contentColumn = new QVBoxLayout;
    contentColumn->setContentsMargins(0, 0, 0, 0);
    contentColumn->setSpacing(0);

    auto *titleBar = new QWidget(this);
    m_titleBar = titleBar;
    titleBar->setObjectName(QStringLiteral("windowTitleBar"));
    titleBar->setFixedHeight(m_frameless ? kTitleBarHeight : 14);
    if (m_frameless) {
        titleBar->installEventFilter(this);
        auto *barLayout = new QHBoxLayout(titleBar);
        barLayout->setContentsMargins(16, 4, 10, 0);
        barLayout->setSpacing(4);
        barLayout->addStretch();
        auto *minBtn = new WindowControlButton(WindowControlButton::Kind::Minimize, titleBar);
        auto *maxBtn = new WindowControlButton(WindowControlButton::Kind::Maximize, titleBar);
        auto *closeBtn = new WindowControlButton(WindowControlButton::Kind::Close, titleBar);
        m_maxButton = maxBtn;
        minBtn->setObjectName(QStringLiteral("windowMinimizeButton"));
        maxBtn->setObjectName(QStringLiteral("windowMaximizeButton"));
        closeBtn->setObjectName(QStringLiteral("windowCloseButton"));
        connect(minBtn, &QPushButton::clicked, this, &QWidget::showMinimized);
        connect(maxBtn, &QPushButton::clicked, this, [this] {
            (isMaximized() || isFullScreen()) ? showNormal() : showMaximized();
        });
        connect(closeBtn, &QPushButton::clicked, this, &QWidget::close);
        barLayout->addWidget(minBtn);
        barLayout->addWidget(maxBtn);
        barLayout->addWidget(closeBtn);
    }
    contentColumn->addWidget(titleBar);

    pages->addWidget(scrollable(buildAccountsPage()));
    pages->addWidget(scrollable(buildNotificationsPage()));
    pages->addWidget(scrollable(buildStatusPage()));
    pages->addWidget(scrollable(buildSystemPage()));
    m_settingsError = label({}, this);
    m_settingsError->setObjectName(QStringLiteral("settingsError"));
    setTextScale(m_settingsError, 0.90);
    m_settingsError->setContentsMargins(32, 4, 32, 10);
    m_settingsError->hide();
    contentColumn->addWidget(m_settingsError);
    contentColumn->addWidget(pages, 1);

    root->addWidget(sidebar);
    root->addLayout(contentColumn, 1);

    connect(buttons, &QButtonGroup::idToggled, pages, [pages](int index, bool checked) {
        if (checked)
            pages->setCurrentIndex(index);
    });

    for (int direction : {-1, 1}) {
        auto *cycle = new QAction(this);
        cycle->setShortcuts(direction == 1 ? QKeySequence::NextChild : QKeySequence::PreviousChild);
        connect(cycle, &QAction::triggered, this, [buttons, pages, direction] {
            const int count = pages->count();
            auto *button = buttons->button((pages->currentIndex() + count + direction) % count);
            button->setFocus(Qt::ShortcutFocusReason);
            button->click();
        });
        addAction(cycle);
    }

    if (m_frameless) {
        constexpr Qt::Edges allEdges[8] = {
            Qt::TopEdge,
            Qt::BottomEdge,
            Qt::LeftEdge,
            Qt::RightEdge,
            Qt::LeftEdge | Qt::TopEdge,
            Qt::RightEdge | Qt::TopEdge,
            Qt::LeftEdge | Qt::BottomEdge,
            Qt::RightEdge | Qt::BottomEdge,
        };
        for (Qt::Edges edges : allEdges)
            m_resizeGrips.append(new ResizeGrip(edges, this));
        updateResizeGrips();
    }

    updateIntervalHint();
    updateAccountButtons();
}

QWidget *SettingsWindow::buildAccountsPage()
{
    auto *page = new QWidget;
    m_cancelAuth = new ActionButton(ActionButton::Role::Secondary,
                                    QStringLiteral("Cancel"), page);
    m_cancelAuth->setObjectName(QStringLiteral("cancelAuthButton"));
    m_cancelAuth->hide();

    m_addAccount = primaryAction(QStringLiteral("addAccountButton"),
                                 QStringLiteral("Add Account"), Symbol::Add, page);
    auto *layout = pageLayout(page, QStringLiteral("Accounts"),
                              QStringLiteral("Each Gmail account syncs independently."),
                              m_addAccount, m_cancelAuth);
    m_accountMessage = label({}, page);
    m_accountMessage->setObjectName(QStringLiteral("accountMessage"));
    setTextScale(m_accountMessage, 0.91);
    m_accountMessage->setContentsMargins(2, 0, 2, 6);
    m_accountMessage->hide();
    layout->addWidget(m_accountMessage);

    m_authUrlBanner = new CardFrame(page);
    m_authUrlBanner->setObjectName(QStringLiteral("authUrlBanner"));
    auto *urlLayout = new QHBoxLayout(m_authUrlBanner);
    urlLayout->setContentsMargins(12, 10, 12, 12);
    urlLayout->setSpacing(8);
    m_authUrlField = new QLineEdit(m_authUrlBanner);
    m_authUrlField->setObjectName(QStringLiteral("authUrlField"));
    m_authUrlField->setReadOnly(true);
    m_authUrlField->setToolTip(QStringLiteral("Copy and open this URL in your browser to complete sign-in"));
    auto *copyUrlBtn = new ActionButton(ActionButton::Role::Secondary,
                                        QStringLiteral("Copy URL"), m_authUrlBanner);
    copyUrlBtn->setObjectName(QStringLiteral("copyAuthUrlButton"));
    urlLayout->addWidget(m_authUrlField, 1);
    urlLayout->addWidget(copyUrlBtn, 0);
    m_authUrlBanner->hide();
    layout->addWidget(m_authUrlBanner);
    connect(copyUrlBtn, &QPushButton::clicked, this, [this] {
        if (m_authUrlField && !m_authUrlField->text().isEmpty()) {
            QApplication::clipboard()->setText(m_authUrlField->text());
            setAccountMessage(QStringLiteral("Authorization URL copied to clipboard."), false);
        }
    });

    m_emptyAccounts = new QWidget(page);
    m_emptyAccounts->setObjectName(QStringLiteral("emptyAccounts"));
    auto *empty = new QVBoxLayout(m_emptyAccounts);
    empty->setSpacing(8);
    empty->addStretch();
    empty->addWidget(emptyMailEmblem(m_emptyAccounts), 0, Qt::AlignHCenter);
    empty->addSpacing(4);
    auto *title = label(QStringLiteral("No accounts yet"), page);
    setTextScale(title, 1.12, QFont::DemiBold, -0.15);
    empty->addWidget(title, 0, Qt::AlignHCenter);
    auto *hint = label(QStringLiteral("Add a Gmail account to get desktop notifications."), page, true);
    setTextScale(hint, 0.91);
    hint->setAlignment(Qt::AlignCenter);
    empty->addWidget(hint);
    empty->addStretch();
    layout->addWidget(m_emptyAccounts, 1);

    m_accounts = new QTreeWidget(page);
    m_accounts->setObjectName(QStringLiteral("accountsTree"));
    m_accounts->setAccessibleName(QStringLiteral("Gmail accounts"));
    m_accounts->setHeaderLabels({QStringLiteral("Account"), QStringLiteral("Last synchronization")});
    m_accounts->setHeaderHidden(true);
    m_accounts->setRootIsDecorated(false);
    m_accounts->setUniformRowHeights(true);
    m_accounts->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    m_accounts->setMouseTracking(true);
    m_accounts->setSelectionMode(QAbstractItemView::SingleSelection);
    m_accounts->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_accounts->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_accounts->viewport()->setAutoFillBackground(false);
    m_accounts->header()->setStretchLastSection(false);
    m_accounts->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_accounts->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_accounts->setColumnWidth(1, 174);
    m_accounts->setItemDelegate(new AccountDelegate(m_accounts));
    m_accounts->hide();
    layout->addWidget(m_accounts, 1);

    auto *actionsRow1 = new QHBoxLayout;
    layout->addSpacing(6);
    actionsRow1->setSpacing(8);
    m_editAccount = new ActionButton(ActionButton::Role::Secondary,
                                     icon(Symbol::Edit, SettingsStyle::secondaryText),
                                     QStringLiteral("Edit"), page);
    m_editAccount->setObjectName(QStringLiteral("accountEditButton"));
    m_toggleAccount = new ActionButton(ActionButton::Role::Secondary,
                                       QStringLiteral("Disable"), page);
    m_toggleAccount->setObjectName(QStringLiteral("accountToggleButton"));
    m_checkAccount = new ActionButton(ActionButton::Role::Secondary,
                                      icon(Symbol::Refresh, SettingsStyle::secondaryText),
                                      QStringLiteral("Check"), page);
    m_checkAccount->setObjectName(QStringLiteral("accountCheckButton"));
    for (auto *button : {m_editAccount, m_toggleAccount, m_checkAccount}) {
        button->hide();
        actionsRow1->addWidget(button);
    }
    auto *actionsRow2 = new QHBoxLayout;
    actionsRow2->setSpacing(8);
    m_reauthorize = new ActionButton(ActionButton::Role::Secondary,
                                     icon(Symbol::Refresh, SettingsStyle::secondaryText),
                                     QStringLiteral("Reauthorize"), page);
    m_reauthorize->setObjectName(QStringLiteral("reauthorizeButton"));
    m_removeAccount = new ActionButton(ActionButton::Role::Destructive,
                                       icon(Symbol::Trash, SettingsStyle::danger),
                                       QStringLiteral("Remove"), page);
    m_removeAccount->setObjectName(QStringLiteral("removeAccountButton"));
    m_removeAccount->setProperty("destructive", true);
    for (auto *button : {m_reauthorize, m_removeAccount}) {
        button->hide();
        actionsRow2->addWidget(button);
    }
    actionsRow2->insertStretch(1);
    m_accountActions = new QBoxLayout(QBoxLayout::TopToBottom);
    m_accountActions->setSpacing(8);
    m_accountActions->addLayout(actionsRow1);
    m_accountActions->addLayout(actionsRow2);
    layout->addLayout(m_accountActions);
    layout->addStretch();

    auto *privacyRow = new QHBoxLayout;
    privacyRow->setContentsMargins(2, 0, 0, 0);
    privacyRow->setSpacing(7);
    privacyRow->addWidget(symbolLabel(Symbol::Lock, page, 14, SettingsStyle::subtle), 0, Qt::AlignVCenter);
    auto *privacy = label(
        QStringLiteral("Gmail access is read-only. &nbsp; "
                       "<a style=\"color:#b4afa5; text-decoration:underline;\" "
                       "href=\"%1\">Privacy Policy</a>")
            .arg(QString::fromLatin1(Ipc::kPrivacyPolicyUrl)),
        page, true);
    privacy->setObjectName(QStringLiteral("privacyNotice"));
    privacy->setTextFormat(Qt::RichText);
    setTextScale(privacy, 0.87);
    privacy->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    privacy->setOpenExternalLinks(false);
    privacyRow->addWidget(privacy, 1, Qt::AlignVCenter);
    layout->addLayout(privacyRow);
    connect(privacy, &QLabel::linkActivated, this,
            [](const QString &url) { openDesktopUrl(QUrl(url)); });

    connect(m_addAccount, &QPushButton::clicked, this, &SettingsWindow::addAccountRequested);
    connect(m_cancelAuth, &QPushButton::clicked, this, [this] {
        emit commandRequested({{"action", "cancel"}});
    });
    connect(m_editAccount, &QPushButton::clicked, this, &SettingsWindow::editSelectedAccount);
    connect(m_toggleAccount, &QPushButton::clicked, this, &SettingsWindow::toggleSelectedAccount);
    connect(m_checkAccount, &QPushButton::clicked, this, &SettingsWindow::checkSelectedAccount);
    connect(m_reauthorize, &QPushButton::clicked, this, [this] {
        const QString id = selectedAccountId();
        if (!id.isEmpty())
            emit reauthorizeAccountRequested(id);
    });
    connect(m_removeAccount, &QPushButton::clicked, this, &SettingsWindow::removeSelectedAccount);
    connect(m_accounts, &QTreeWidget::itemSelectionChanged, this, &SettingsWindow::updateAccountButtons);
    return page;
}

QWidget *SettingsWindow::buildNotificationsPage()
{
    auto *page = new QWidget;
    auto *layout = pageLayout(page, QStringLiteral("Notifications"),
                              QStringLiteral("Changes are saved automatically."));
    auto *group = groupLayout(layout);

    auto addSwitch = [&](const QString &name, Symbol symbol, const QString &title,
                         const QString &description, const QString &configKey) {
        auto *row = groupRow(group, symbol);
        auto *copy = new QVBoxLayout;
        copy->setSpacing(2);
        auto *heading = label(title, page);
        setTextScale(heading, 0.96, QFont::DemiBold);
        copy->addWidget(heading);
        auto *desc = label(description, page, true);
        setTextScale(desc, 0.88);
        copy->addWidget(desc);
        row->addLayout(copy, 1);
        auto *control = new SettingsStyle::Switch(title, page);
        control->setObjectName(name);
        control->setAccessibleDescription(description);
        heading->setBuddy(control);
        row->addWidget(control, 0, Qt::AlignVCenter);
        connect(control, &QCheckBox::toggled, this, [this, configKey](bool checked) {
            emitConfigPatch({{QStringLiteral("notifications"), QJsonObject{{configKey, checked}}}});
        });
        return control;
    };
    m_notificationsEnabled = addSwitch(
        QStringLiteral("notificationsEnabledCheck"), Symbol::Bell,
        QStringLiteral("Desktop notifications"), QStringLiteral("Show alerts for new mail."),
        QStringLiteral("enabled"));
    m_showPreview = addSwitch(
        QStringLiteral("showPreviewCheck"), Symbol::Mail,
        QStringLiteral("Message preview"), QStringLiteral("Show a snippet of each message."),
        QStringLiteral("show_preview"));
    m_includeUpdates = addSwitch(
        QStringLiteral("includeUpdatesCheck"), Symbol::Activity,
        QStringLiteral("Updates category"), QStringLiteral("Include Gmail’s Updates tab."),
        QStringLiteral("include_updates"));
    m_priorityAlerts = addSwitch(
        QStringLiteral("priorityAlertsCheck"), Symbol::Alert,
        QStringLiteral("Priority alerts"),
        QStringLiteral("Bypass Do Not Disturb using critical urgency."),
        QStringLiteral("priority_alerts"));
    m_priorityAlerts->setToolTip(
        QStringLiteral("Manage sound, lock screen, or turn off priority alerts separately "
                       "under GNOME Settings -> Notifications -> khat (Priority)."));

    auto *intervalRow = groupRow(group, Symbol::Clock);
    auto *copy = new QVBoxLayout;
    copy->setSpacing(2);
    auto *intervalTitle = label(QStringLiteral("Check interval"), page);
    setTextScale(intervalTitle, 0.96, QFont::DemiBold);
    copy->addWidget(intervalTitle);
    m_intervalHint = label({}, page, true);
    m_intervalHint->setObjectName(QStringLiteral("intervalHint"));
    setTextScale(m_intervalHint, 0.88);
    copy->addWidget(m_intervalHint);
    intervalRow->addLayout(copy, 1);

    auto *stepperFrame = new StepperFrame(page);
    auto *stepper = new QHBoxLayout(stepperFrame);
    stepper->setContentsMargins(0, 0, 0, 0);
    stepper->setSpacing(0);

    m_pollInterval = new QSpinBox(stepperFrame);
    m_pollInterval->setObjectName(QStringLiteral("pollIntervalSpin"));
    m_pollInterval->setAccessibleName(intervalTitle->text());
    m_pollInterval->setRange(kMinPollIntervalMinutes, kMaxPollIntervalMinutes);
    m_pollInterval->setSuffix(QStringLiteral(" min"));
    m_pollInterval->setKeyboardTracking(false);
    m_pollInterval->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_pollInterval->setAlignment(Qt::AlignCenter);
    m_pollInterval->setMinimumWidth(78);
    m_pollInterval->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);
    setTextScale(m_pollInterval, 0.91, QFont::DemiBold, 0.0, true);
    intervalTitle->setBuddy(m_pollInterval);

    auto stepButton = [&](ActionButton::Role role, const QString &symbol, const QString &description) {
        auto *button = new ActionButton(role, symbol, stepperFrame);
        button->setAccessibleName(description);
        button->setAutoRepeat(true);
        button->setFixedWidth(32);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        return button;
    };
    m_decrease = stepButton(ActionButton::Role::StepLeft, QStringLiteral("−"),
                            QStringLiteral("Decrease interval"));
    m_decrease->setObjectName(QStringLiteral("decreaseInterval"));
    m_increase = stepButton(ActionButton::Role::StepRight, QStringLiteral("+"),
                            QStringLiteral("Increase interval"));
    m_increase->setObjectName(QStringLiteral("increaseInterval"));
    connect(m_decrease, &QPushButton::clicked, m_pollInterval, &QSpinBox::stepDown);
    connect(m_increase, &QPushButton::clicked, m_pollInterval, &QSpinBox::stepUp);
    stepper->addWidget(m_decrease);
    stepper->addWidget(m_pollInterval);
    stepper->addWidget(m_increase);
    QWidget::setTabOrder(m_decrease, m_pollInterval);
    QWidget::setTabOrder(m_pollInterval, m_increase);
    intervalRow->addWidget(stepperFrame, 0, Qt::AlignVCenter);

    auto *testRow = groupRow(group, Symbol::Bell);
    auto *testCopy = new QVBoxLayout;
    testCopy->setSpacing(2);
    auto *testTitle = label(QStringLiteral("Test alert"), page);
    setTextScale(testTitle, 0.96, QFont::DemiBold);
    testCopy->addWidget(testTitle);
    m_testNotificationStatus = label(QStringLiteral("Verify desktop notifications are delivered."),
                                     page, true);
    m_testNotificationStatus->setObjectName(QStringLiteral("testNotificationStatus"));
    setTextScale(m_testNotificationStatus, 0.88);
    testCopy->addWidget(m_testNotificationStatus);
    testRow->addLayout(testCopy, 1);
    m_testNotification = new ActionButton(ActionButton::Role::Secondary,
                                          QStringLiteral("Send test"), page);
    m_testNotification->setObjectName(QStringLiteral("testNotificationButton"));
    testRow->addWidget(m_testNotification, 0, Qt::AlignVCenter);
    connect(m_testNotification, &QPushButton::clicked, this, [this] {
        if (m_testNotificationStatus) {
            m_testNotificationStatus->setText(QStringLiteral("Sending test notification..."));
            setTextColor(m_testNotificationStatus, SettingsStyle::secondaryText);
        }
        emit commandRequested({{"action", "test_notification"}});
    });

    m_notificationDeliveryError = label({}, page);
    m_notificationDeliveryError->setObjectName(QStringLiteral("notificationDeliveryError"));
    setTextScale(m_notificationDeliveryError, 0.89);
    setTextColor(m_notificationDeliveryError, SettingsStyle::danger);
    m_notificationDeliveryError->setContentsMargins(2, 4, 2, 0);
    m_notificationDeliveryError->hide();
    layout->addWidget(m_notificationDeliveryError);

    layout->addSpacing(8);
    auto *excludedNote = label(
        QStringLiteral("Always excluded: Promotions, Social, Forums, Spam, and Trash."), page, true);
    excludedNote->setObjectName(QStringLiteral("excludedCategoriesNote"));
    setTextScale(excludedNote, 0.86);
    excludedNote->setContentsMargins(2, 0, 2, 0);
    layout->addWidget(excludedNote);
    layout->addStretch();

    connect(m_pollInterval, &QSpinBox::valueChanged, this, [this](int minutes) {
        emitConfigPatch({{QStringLiteral("notifications"),
                          QJsonObject{{QStringLiteral("poll_interval_minutes"), minutes}}}});
        updateIntervalHint();
    });
    return page;
}

QWidget *SettingsWindow::buildStatusPage()
{
    auto *page = new QWidget;
    m_checkNow = primaryAction(QStringLiteral("checkNowButton"),
                               QStringLiteral("Check now"), Symbol::Refresh, page);
    auto *layout = pageLayout(page, QStringLiteral("Status"),
                              QStringLiteral("Connection and sync activity across all accounts."),
                              m_checkNow);
    auto *group = groupLayout(layout);
    auto addValue = [&](const QString &name, Symbol symbol, const QString &title,
                        QWidget **outRow = nullptr) {
        auto *row = groupRow(group, symbol, outRow);
        auto *key = label(title, page, true);
        setTextScale(key, 0.94);
        key->setMinimumHeight(26);
        auto *value = label({}, page);
        value->setObjectName(name);
        value->setAccessibleName(title);
        setTextScale(value, 0.94, QFont::Medium, 0.0, true);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row->addWidget(key, 2);
        row->addWidget(value, 3);
        return value;
    };
    m_monitoringState = addValue(QStringLiteral("monitoringStateValue"), Symbol::Play,
                                 QStringLiteral("Monitoring"));
    m_connection = addValue(QStringLiteral("connectionValue"), Symbol::Activity,
                            QStringLiteral("Connection"));
    m_lastSync = addValue(QStringLiteral("lastSyncValue"), Symbol::Check,
                          QStringLiteral("Last successful sync"));
    m_nextCheck = addValue(QStringLiteral("nextCheckValue"), Symbol::Clock,
                           QStringLiteral("Next scheduled check"));
    m_pubsubStatus = addValue(QStringLiteral("pubsubValue"), Symbol::Bell,
                              QStringLiteral("Pub/Sub"));
    m_backoffCount = addValue(QStringLiteral("backoffValue"), Symbol::Alert,
                              QStringLiteral("Backoff failures"), &m_backoffRow);
    m_backoffRow->hide();
    m_lastError = addValue(QStringLiteral("lastErrorValue"), Symbol::Alert,
                           QStringLiteral("Last error"));

    layout->addSpacing(12);
    CardFrame *acctCard = nullptr;
    m_accountStatusLayout = groupLayout(layout, &acctCard);
    m_accountStatusCard = acctCard;
    m_accountStatusCard->setObjectName(QStringLiteral("accountStatusCard"));
    m_accountStatusCard->hide();

    layout->addStretch();
    connect(m_checkNow, &QPushButton::clicked, this, &SettingsWindow::checkNow);
    return page;
}

QWidget *SettingsWindow::buildSystemPage()
{
    auto *page = new QWidget;
    auto *layout = pageLayout(page, QStringLiteral("System"),
                              QStringLiteral("Choose when khat runs and check your installation."));

    auto *lifeGroup = groupLayout(layout);

    auto addSysSwitch = [&](const QString &name, Symbol symbol, const QString &title,
                            const QString &desc, QLabel **outDesc = nullptr) {
        auto *row = groupRow(lifeGroup, symbol);
        auto *copy = new QVBoxLayout;
        copy->setSpacing(2);
        auto *heading = label(title, page);
        setTextScale(heading, 0.96, QFont::DemiBold);
        copy->addWidget(heading);
        auto *sub = label(desc, page, true);
        setTextScale(sub, 0.87);
        copy->addWidget(sub);
        if (outDesc)
            *outDesc = sub;
        row->addLayout(copy, 1);
        auto *sw = new SettingsStyle::Switch(title, page);
        sw->setObjectName(name);
        sw->setAccessibleDescription(desc);
        heading->setBuddy(sw);
        row->addWidget(sw, 0, Qt::AlignVCenter);
        return sw;
    };

    m_runInBackground = addSysSwitch(
        QStringLiteral("runInBackgroundSwitch"), Symbol::Activity,
        QStringLiteral("Run in background"),
        QStringLiteral("Keep checking for mail after you close Settings."));
    connect(m_runInBackground, &QCheckBox::toggled, this, [this](bool checked) {
        emitConfigPatch({{QStringLiteral("run_in_background"), checked}});
    });

    m_startAtLogin = addSysSwitch(
        QStringLiteral("startAtLoginSwitch"), Symbol::Play,
        QStringLiteral("Start at login"),
        QStringLiteral("Enable the khat.service systemd user unit at login."),
        &m_startAtLoginDesc);
    connect(m_startAtLogin, &QCheckBox::toggled, this, [this](bool checked) {
        emit commandRequested({{"action", "autostart"},
                               {"value", checked ? QStringLiteral("enable") : QStringLiteral("disable")}});
    });

    auto *pauseRow = groupRow(lifeGroup, Symbol::Pause);
    auto *pauseCopy = new QVBoxLayout;
    pauseCopy->setSpacing(2);
    auto *pauseTitle = label(QStringLiteral("Scheduled polling"), page);
    setTextScale(pauseTitle, 0.96, QFont::DemiBold);
    pauseCopy->addWidget(pauseTitle);
    auto *pauseDesc = label(
        QStringLiteral("Pause periodic interval checks. Pub/Sub events keep working if enabled."),
        page, true);
    setTextScale(pauseDesc, 0.87);
    pauseCopy->addWidget(pauseDesc);
    pauseRow->addLayout(pauseCopy, 1);
    m_pauseResume = new ActionButton(ActionButton::Role::Secondary,
                                     icon(Symbol::Pause, SettingsStyle::secondaryText),
                                     QStringLiteral("Pause polling"), page);
    m_pauseResume->setObjectName(QStringLiteral("pauseResumeButton"));
    pauseRow->addWidget(m_pauseResume, 0, Qt::AlignVCenter);
    connect(m_pauseResume, &QPushButton::clicked, this, &SettingsWindow::togglePauseMonitoring);

    auto *pubsubRow = groupRow(lifeGroup, Symbol::Bell);
    auto *pubsubCopy = new QVBoxLayout;
    pubsubCopy->setSpacing(2);
    auto *pubsubTitle = label(QStringLiteral("Pub/Sub push"), page);
    setTextScale(pubsubTitle, 0.96, QFont::DemiBold);
    pubsubCopy->addWidget(pubsubTitle);
    auto *pubsubDesc = label(
        QStringLiteral("Pause instant push events. Scheduled polling keeps working if enabled."),
        page, true);
    setTextScale(pubsubDesc, 0.87);
    pubsubCopy->addWidget(pubsubDesc);
    pubsubRow->addLayout(pubsubCopy, 1);
    m_pauseResumePubSub = new ActionButton(ActionButton::Role::Secondary,
                                           icon(Symbol::Pause, SettingsStyle::secondaryText),
                                           QStringLiteral("Pause Pub/Sub"), page);
    m_pauseResumePubSub->setObjectName(QStringLiteral("pauseResumePubSubButton"));
    pubsubRow->addWidget(m_pauseResumePubSub, 0, Qt::AlignVCenter);
    connect(m_pauseResumePubSub, &QPushButton::clicked, this, &SettingsWindow::togglePausePubSub);

    auto *quitRow = groupRow(lifeGroup, Symbol::Power);
    auto *quitCopy = new QVBoxLayout;
    quitCopy->setSpacing(2);
    auto *quitTitle = label(QStringLiteral("Quit khat"), page);
    setTextScale(quitTitle, 0.96, QFont::DemiBold);
    quitCopy->addWidget(quitTitle);
    auto *quitDesc = label(
        QStringLiteral("Stop checking mail and close Settings."), page, true);
    setTextScale(quitDesc, 0.87);
    quitCopy->addWidget(quitDesc);
    quitRow->addLayout(quitCopy, 1);
    m_quitKhat = new ActionButton(ActionButton::Role::Destructive,
                                  icon(Symbol::Power, SettingsStyle::danger),
                                  QStringLiteral("Quit khat"), page);
    m_quitKhat->setObjectName(QStringLiteral("quitKhatButton"));
    m_quitKhat->setProperty("destructive", true);
    quitRow->addWidget(m_quitKhat, 0, Qt::AlignVCenter);
    connect(m_quitKhat, &QPushButton::clicked, this, &SettingsWindow::requestQuit);

    layout->addSpacing(12);
    auto *diagGroup = groupLayout(layout);
    auto addReadOnly = [&](const QString &name, Symbol symbol, const QString &title) {
        auto *row = groupRow(diagGroup, symbol);
        auto *key = label(title, page, true);
        setTextScale(key, 0.92);
        auto *val = label({}, page);
        val->setObjectName(name);
        setTextScale(val, 0.92, QFont::Medium);
        val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        row->addWidget(key, 2);
        row->addWidget(val, 3);
        return val;
    };
    m_oauthClientValue = addReadOnly(QStringLiteral("oauthClientValue"), Symbol::Lock,
                                     QStringLiteral("OAuth client"));
    m_profileValue = addReadOnly(QStringLiteral("installedProfileValue"), Symbol::Sliders,
                                 QStringLiteral("Profile"));
    m_aboutVersion = addReadOnly(QStringLiteral("aboutVersionValue"), Symbol::Check,
                                 QStringLiteral("Version"));

    auto *logsRow = groupRow(diagGroup, Symbol::Activity);
    auto *logsText = label(QStringLiteral("Logs: journalctl --user -u khat.service -f"), page, true);
    setTextScale(logsText, 0.87);
    logsText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    logsRow->addWidget(logsText, 1);
    auto *copyLogsBtn = new ActionButton(ActionButton::Role::Secondary,
                                         QStringLiteral("Copy"), page);
    copyLogsBtn->setObjectName(QStringLiteral("copyLogsCommandButton"));
    logsRow->addWidget(copyLogsBtn, 0);
    connect(copyLogsBtn, &QPushButton::clicked, this, [] {
        QApplication::clipboard()->setText(QStringLiteral("journalctl --user -u khat.service -f"));
    });

    layout->addSpacing(10);
    auto *links = label(
        QStringLiteral(
            "<a style=\"color:#b4afa5; text-decoration:underline;\" href=\"%1\">Privacy Policy</a>"
            " &nbsp;·&nbsp; "
            "<a style=\"color:#b4afa5; text-decoration:underline;\" href=\"%2\">Terms</a>"
            " &nbsp;·&nbsp; "
            "<a style=\"color:#b4afa5; text-decoration:underline;\" href=\"%3\">Support</a>"
            " &nbsp;·&nbsp; "
            "<a style=\"color:#b4afa5; text-decoration:underline;\" href=\"%4\">Docs</a>"
            " &nbsp;·&nbsp; "
            "<a style=\"color:#b4afa5; text-decoration:underline;\" href=\"%5\">Google Permissions</a>")
            .arg(QString::fromLatin1(Ipc::kPrivacyPolicyUrl),
                 QString::fromLatin1(Ipc::kTermsUrl),
                 QString::fromLatin1(Ipc::kSupportUrl),
                 QString::fromLatin1(Ipc::kDocsUrl),
                 QString::fromLatin1(Ipc::kGooglePermissionsUrl)),
        page, true);
    links->setObjectName(QStringLiteral("aboutLinks"));
    links->setTextFormat(Qt::RichText);
    setTextScale(links, 0.87);
    links->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    links->setOpenExternalLinks(false);
    links->setContentsMargins(2, 0, 2, 0);
    connect(links, &QLabel::linkActivated, this,
            [](const QString &url) { openDesktopUrl(QUrl(url)); });
    layout->addWidget(links);
    layout->addStretch();
    return page;
}

void SettingsWindow::setRemovalConfirmation(
    std::function<bool(const QString &accountEmail)> handler)
{
    m_confirmRemoval = std::move(handler);
}

void SettingsWindow::setQuitConfirmation(std::function<bool()> handler)
{
    m_confirmQuit = std::move(handler);
}

void SettingsWindow::showCommandError(const QString &error)
{
    if (error.isEmpty()) {
        return;
    }
    if (m_settingsError) {
        m_settingsError->setText(error);
        m_settingsError->show();
    }
    // Restore optimistic controls when the daemon rejected the edit.
    populateNotifications();
    populateSystemPage();
}

void SettingsWindow::showTestNotificationResult(bool ok, const QString &message)
{
    if (!m_testNotificationStatus) {
        return;
    }
    m_testNotificationStatus->setText(message);
    setTextColor(m_testNotificationStatus, ok ? SettingsStyle::accent : SettingsStyle::danger);
}

void SettingsWindow::emitConfigPatch(const QJsonObject &patch)
{
    if (m_snapshot.isEmpty() || patch.isEmpty()) {
        return;
    }
    emit commandRequested({{QStringLiteral("action"), QStringLiteral("config_patch")},
                           {QStringLiteral("patch"), patch}});
}

void SettingsWindow::setAuthorizationBusy(bool busy)
{
    if (m_authorizationBusy == busy) {
        return;
    }
    m_authorizationBusy = busy;
    if (m_addAccount) {
        m_addAccount->setText(busy ? QStringLiteral("Authorizing…")
                                   : QStringLiteral("Add Account"));
    }
    if (m_cancelAuth) {
        m_cancelAuth->setVisible(busy);
    }
    updateAccountButtons();
}

void SettingsWindow::setAccountMessage(const QString &message, bool error)
{
    if (!m_accountMessage) {
        return;
    }
    m_accountMessage->setText(message);
    if (!message.isEmpty()) {
        QFont font = m_accountMessage->font();
        font.setBold(error);
        applyCleanFont(font);
        m_accountMessage->setFont(font);
        setTextColor(m_accountMessage, error ? SettingsStyle::danger : SettingsStyle::secondaryText);
    }
    m_accountMessage->setVisible(!message.isEmpty());
}

bool SettingsWindow::applySnapshot(const QJsonObject &snapshot)
{
    const auto config = snapshot.value("config");
    if (snapshot.value("version").toInt() != 1 || !config.isObject())
        return false;
    const auto previous = m_snapshot.value("config");
    if (previous != config && !appConfigFromJson(config.toObject(), &m_remoteConfig, nullptr))
        return false;

    const auto changed = [&](const char *key) {
        return previous.isUndefined()
            || previous.toObject().value(key) != config.toObject().value(key);
    };
    const bool accountsChanged = changed("accounts")
        || m_snapshot.value("states") != snapshot.value("states");
    const bool preferencesChanged = changed("notifications");
    const auto saveError = snapshot.value("notificationError").toString();
    const auto deliveryError = snapshot.value("lastNotificationError").toString();
    const auto authUrl = snapshot.value("authUrl").toString();
    m_snapshot = snapshot;
    setAuthorizationBusy(snapshot.value("busy").toBool());
    setAccountMessage(snapshot.value("message").toString(), snapshot.value("error").toBool());
    if (m_authUrlBanner && m_authUrlField) {
        m_authUrlField->setText(authUrl);
        m_authUrlBanner->setVisible(!authUrl.isEmpty());
    }
    m_settingsError->setText(saveError);
    m_settingsError->setVisible(!saveError.isEmpty());
    if (m_notificationDeliveryError) {
        m_notificationDeliveryError->setText(
            deliveryError.isEmpty() ? QString()
                                    : QStringLiteral("Delivery error: %1").arg(deliveryError));
        m_notificationDeliveryError->setVisible(!deliveryError.isEmpty());
    }
    if (preferencesChanged || !saveError.isEmpty())
        populateNotifications();
    if (accountsChanged) {
        populateAccounts();
        populateAccountStatusList();
    } else {
        // Pause, connectivity and suspend events can arrive without a row change.
        updateAccountButtons();
    }
    populateSystemPage();
    refreshStatus();
    return true;
}

void SettingsWindow::populateNotifications()
{
    const auto &notifications = m_remoteConfig.notifications;
    const QSignalBlocker enabledBlocker(m_notificationsEnabled);
    const QSignalBlocker intervalBlocker(m_pollInterval);
    const QSignalBlocker updatesBlocker(m_includeUpdates);
    const QSignalBlocker previewBlocker(m_showPreview);
    const QSignalBlocker priorityBlocker(m_priorityAlerts);

    m_notificationsEnabled->setChecked(notifications.enabled);
    m_pollInterval->setValue(notifications.pollIntervalMinutes);
    m_includeUpdates->setChecked(notifications.includeUpdates);
    m_showPreview->setChecked(notifications.showPreview);
    m_priorityAlerts->setChecked(notifications.priorityAlerts);
    updateIntervalHint();
}

void SettingsWindow::populateAccounts()
{
    if (!m_accounts) {
        return;
    }

    const QString previousId = selectedAccountId();
    const QSignalBlocker blocker(m_accounts);
    m_accounts->clear();

    QHash<QString, QJsonObject> states;
    for (const auto &entry : m_snapshot.value("states").toArray()) {
        const auto state = entry.toObject();
        states.insert(state.value("id").toString(), state);
    }

    QTreeWidgetItem *selectedItem = nullptr;
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        const QString name = account.displayName.simplified();
        const bool hasName = !name.isEmpty() && name != account.email;
        auto *item = new QTreeWidgetItem(m_accounts);
        const QString labelText = hasName ? QStringLiteral("%1 <%2>").arg(name, account.email)
                                          : account.email;
        item->setText(0, labelText);
        item->setData(0, Qt::UserRole, account.id);
        item->setData(0, AccountDelegate::Title, hasName ? name : account.email);
        item->setData(0, AccountDelegate::Detail, hasName ? account.email : QString());
        QString tip = labelText;
        if (!account.pubsubTopic.isEmpty()) {
            tip += QStringLiteral("\nPub/Sub: %1").arg(account.pubsubTopic);
        }
        item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(tip.toHtmlEscaped()));

        const auto state = states.value(account.id);
        const auto error = state.value("error").toString();
        const auto push = state.value("push").toString();
        const auto last = state.value("last").toInteger();
        QString status = QStringLiteral("Not synced yet");
        QString detail;
        QRgb color = SettingsStyle::muted;
        if (!account.enabled) {
            status = QStringLiteral("Disabled");
        } else if (!error.isEmpty()) {
            status = QStringLiteral("Error");
            detail = error.simplified();
            color = SettingsStyle::danger;
        } else if (last > 0) {
            status = QStringLiteral("Synced");
            detail = formatEpoch(last);
            color = SettingsStyle::accent;
        } else if (state.value("baseline").toBool()) {
            status = QStringLiteral("Baseline ready");
            if (!push.isEmpty()) {
                detail = push;
            }
        } else if (!push.isEmpty()) {
            detail = push;
        }
        item->setText(1, detail.isEmpty() ? status : status + ' ' + detail);
        item->setData(1, AccountDelegate::Title, status);
        item->setData(1, AccountDelegate::Detail, detail);
        item->setForeground(1, QColor(color));
        QString statusTip = item->text(1);
        if (account.enabled && last > 0 && !push.isEmpty())
            statusTip += QStringLiteral(" · Pub/Sub · ") + push;
        item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(statusTip.toHtmlEscaped()));
        if (account.id == previousId) {
            selectedItem = item;
        }
    }

    const int count = m_accounts->topLevelItemCount();
    m_emptyAccounts->setVisible(count == 0);
    m_accounts->setVisible(count > 0);
    for (auto *btn : {m_editAccount, m_toggleAccount, m_checkAccount, m_reauthorize, m_removeAccount}) {
        if (btn)
            btn->setVisible(count > 0);
    }
    updateAccountLayout();
    if (count > 0) {
        const int height = m_accounts->sizeHintForRow(0);
        m_accounts->setMinimumHeight(height);
        m_accounts->setMaximumHeight(height * count);
    }
    if (!selectedItem && count > 0) {
        selectedItem = m_accounts->topLevelItem(0);
    }
    if (selectedItem) {
        m_accounts->setCurrentItem(selectedItem);
    }
    updateAccountButtons();
}

void SettingsWindow::populateAccountStatusList()
{
    if (!m_accountStatusLayout || !m_accountStatusCard) {
        return;
    }
    // Rows and dividers are nested layouts. Deleting their layout items alone
    // leaves the old widgets parented to the card, still painting over new rows.
    const auto children = m_accountStatusCard->findChildren<QWidget *>(
        Qt::FindDirectChildrenOnly);
    qDeleteAll(children);
    while (auto *item = m_accountStatusLayout->takeAt(0))
        delete item;
    if (m_remoteConfig.accounts.isEmpty()) {
        m_accountStatusCard->hide();
        return;
    }
    QHash<QString, QJsonObject> states;
    for (const auto &entry : m_snapshot.value("states").toArray()) {
        const auto st = entry.toObject();
        states.insert(st.value("id").toString(), st);
    }
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        auto *row = groupRow(m_accountStatusLayout, Symbol::Mail);
        auto *nameLbl = label(account.email, m_accountStatusCard);
        setTextScale(nameLbl, 0.90, QFont::Medium);
        row->addWidget(nameLbl, 2);
        const QJsonObject st = states.value(account.id);
        const qint64 nextDue = st.value("nextDue").toInteger();
        const QString push = st.value("push").toString();
        QString detail;
        if (!account.enabled) {
            detail = QStringLiteral("Disabled");
        } else {
            if (nextDue > 0) {
                detail = QStringLiteral("Next: %1").arg(formatEpoch(nextDue));
            }
            if (!push.isEmpty()) {
                detail = detail.isEmpty() ? push : detail + QStringLiteral(" · ") + push;
            }
            if (detail.isEmpty()) {
                detail = st.value("authorized").toBool() ? QStringLiteral("Ready")
                                                         : QStringLiteral("Needs auth");
            }
        }
        auto *detailLbl = label(detail, m_accountStatusCard, true);
        setTextScale(detailLbl, 0.86, QFont::Normal, 0.0, true);
        detailLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(detailLbl, 3);
    }
    m_accountStatusCard->show();
}

void SettingsWindow::populateSystemPage()
{
    if (!m_runInBackground || !m_startAtLogin || !m_pauseResume) {
        return;
    }
    {
        const QSignalBlocker blocker(m_runInBackground);
        m_runInBackground->setChecked(m_remoteConfig.runInBackground);
    }

    const QJsonObject autostart = m_snapshot.value(QStringLiteral("autostart")).toObject();
    const bool sysAvail = autostart.value(QStringLiteral("available")).toBool();
    const bool sysInstalled = autostart.value(QStringLiteral("installed")).toBool();
    const bool sysEnabled = autostart.value(QStringLiteral("enabled")).toBool();
    {
        const QSignalBlocker blocker(m_startAtLogin);
        m_startAtLogin->setChecked(sysEnabled);
        m_startAtLogin->setEnabled(sysAvail && sysInstalled);
    }
    if (m_startAtLoginDesc) {
        const QString autostartErr = autostart.value(QStringLiteral("error")).toString();
        if (!autostartErr.isEmpty()) {
            m_startAtLoginDesc->setText(autostartErr);
            setTextColor(m_startAtLoginDesc, SettingsStyle::danger);
        } else if (!autostart.contains(QStringLiteral("available"))) {
            m_startAtLoginDesc->setText(QStringLiteral("Enable the khat.service systemd user unit at login."));
            setTextColor(m_startAtLoginDesc, SettingsStyle::secondaryText);
        } else if (!sysAvail) {
            m_startAtLoginDesc->setText(QStringLiteral("Unavailable (systemctl --user not found)."));
            setTextColor(m_startAtLoginDesc, SettingsStyle::secondaryText);
        } else if (!sysInstalled) {
            m_startAtLoginDesc->setText(QStringLiteral("Systemd user unit is not installed."));
            setTextColor(m_startAtLoginDesc, SettingsStyle::secondaryText);
        } else {
            m_startAtLoginDesc->setText(
                QStringLiteral("Start khat automatically when you sign in to your desktop."));
            setTextColor(m_startAtLoginDesc, SettingsStyle::secondaryText);
        }
        m_startAtLogin->setAccessibleDescription(m_startAtLoginDesc->text());
    }

    const bool paused = m_snapshot.value(QStringLiteral("pollingPaused"))
                            .toBool(m_snapshot.value(QStringLiteral("paused")).toBool());
    const bool pubsubPaused = m_snapshot.value(QStringLiteral("pubsubPaused")).toBool();
    const bool removing = m_snapshot.value(QStringLiteral("removing")).toBool();
    m_quitKhat->setEnabled(!removing);
    m_quitKhat->setToolTip(removing ? QStringLiteral("Finishing account removal…") : QString());
    m_pauseResume->setText(paused ? QStringLiteral("Resume polling")
                                  : QStringLiteral("Pause polling"));
    m_pauseResume->setIcon(icon(paused ? Symbol::Play : Symbol::Pause, SettingsStyle::secondaryText));
    if (m_pauseResumePubSub) {
        m_pauseResumePubSub->setText(pubsubPaused ? QStringLiteral("Resume Pub/Sub")
                                                  : QStringLiteral("Pause Pub/Sub"));
        m_pauseResumePubSub->setIcon(
            icon(pubsubPaused ? Symbol::Play : Symbol::Pause, SettingsStyle::secondaryText));
    }

    if (m_oauthClientValue) {
        const QJsonObject client = m_snapshot.value(QStringLiteral("oauthClient")).toObject();
        const QString source = client.value(QStringLiteral("source")).toString();
        const bool valid = client.value(QStringLiteral("valid")).toBool();
        const QString err = client.value(QStringLiteral("error")).toString();
        if (source.isEmpty()) {
            m_oauthClientValue->setText(QStringLiteral("Unknown"));
        } else {
            const QString srcLabel = source == QStringLiteral("custom-override")
                ? QStringLiteral("Custom override")
                : QStringLiteral("Built-in");
            m_oauthClientValue->setText(
                valid ? QStringLiteral("%1 (valid)").arg(srcLabel)
                      : QStringLiteral("%1 (invalid)").arg(srcLabel));
            setTextColor(m_oauthClientValue, valid ? SettingsStyle::accent : SettingsStyle::danger);
            m_oauthClientValue->setToolTip(err);
        }
    }
    if (m_profileValue) {
        const bool hasCli = m_snapshot.value(QStringLiteral("hasCli")).toBool();
        const bool hasGui = m_snapshot.value(QStringLiteral("hasGui")).toBool(true);
        const QString profile = (hasCli && hasGui) ? QStringLiteral("CLI & GUI")
            : hasGui                               ? QStringLiteral("GUI only")
                                                   : QStringLiteral("CLI only");
        m_profileValue->setText(profile);
    }
    if (m_aboutVersion) {
        const QString ver = m_snapshot.value(QStringLiteral("versionName"))
                                .toString(QStringLiteral(KHAT_VERSION));
        m_aboutVersion->setText(QStringLiteral("khat %1").arg(ver));
    }
}

void SettingsWindow::refreshStatus()
{
    if (!m_lastSync || !m_nextCheck || !m_connection || !m_lastError || !m_checkNow) {
        return;
    }

    qint64 lastSuccess = m_snapshot.value("success").toInteger();
    QString lastError = m_snapshot.value("lastError").toString();
    for (const auto &entry : m_snapshot.value("states").toArray()) {
        const auto state = entry.toObject();
        lastSuccess = qMax(lastSuccess, state.value("last").toInteger());
        if (lastError.isEmpty())
            lastError = state.value("error").toString();
    }

    m_lastSync->setText(lastSuccess > 0 ? formatEpoch(lastSuccess)
                                        : QStringLiteral("Never"));
    auto connection = m_snapshot.value("connection").toString(QStringLiteral("Unknown"));
    const QRgb connectionColor = connection == "Online" ? SettingsStyle::accent
                               : connection == "Offline" ? SettingsStyle::danger
                                                         : SettingsStyle::muted;
    if (auto *dot = findChild<StatusDot *>(QStringLiteral("networkDot")))
        dot->setColor(connectionColor);
    m_networkState->setText(connection);
    setTextColor(m_networkState,
                 connection == "Offline" ? SettingsStyle::danger : SettingsStyle::secondaryText);
    const auto push = m_snapshot.value("push").toString();
    const bool pubsubPaused = m_snapshot.value("pubsubPaused").toBool();
    if (m_pubsubStatus) {
        m_pubsubStatus->setText(pubsubPaused ? QStringLiteral("Paused")
                                             : (push.isEmpty() ? QStringLiteral("Not configured") : push));
        setTextColor(m_pubsubStatus, pubsubPaused ? SettingsStyle::danger : SettingsStyle::text);
    }
    m_connection->setText(connection);

    const bool running = m_snapshot.value("running").toBool();
    const bool checking = m_snapshot.value("checking").toBool();
    const bool paused = m_snapshot.value("pollingPaused")
                            .toBool(m_snapshot.value("paused").toBool());
    const bool suspended = m_snapshot.value("suspended").toBool();
    const bool online = m_snapshot.value("online").toBool(true);
    const int backoff = m_snapshot.value("backoff").toInt();
    const qint64 next = m_snapshot.value("next").toInteger();

    if (m_monitoringState) {
        QString monText = QStringLiteral("Idle");
        QRgb monColor = SettingsStyle::muted;
        if (monitoringPaused(m_snapshot)) {
            monText = QStringLiteral("Paused");
            monColor = SettingsStyle::danger;
        } else if (suspended) {
            monText = QStringLiteral("Suspended");
        } else if (checking) {
            monText = QStringLiteral("Checking…");
            monColor = SettingsStyle::accent;
        } else if (running) {
            monText = paused ? QStringLiteral("Push only") : QStringLiteral("Active");
            monColor = SettingsStyle::accent;
        }
        m_monitoringState->setText(monText);
        setTextColor(m_monitoringState, monColor);
    }

    if (m_backoffRow && m_backoffCount) {
        m_backoffRow->setVisible(backoff > 0);
        m_backoffCount->setText(QString::number(backoff));
        setTextColor(m_backoffCount, SettingsStyle::danger);
    }

    if (paused)
        m_nextCheck->setText(QStringLiteral("Paused"));
    else if (!running)
        m_nextCheck->setText(QStringLiteral("Not running"));
    else if (next > 0)
        m_nextCheck->setText(formatEpoch(next));
    else if (running && !online)
        m_nextCheck->setText(QStringLiteral("Deferred until online"));
    else
        m_nextCheck->setText(QStringLiteral("Not scheduled"));

    m_checkNow->setText(checking ? QStringLiteral("Checking…") : QStringLiteral("Check now"));
    m_checkNow->setEnabled(running && !checking && !monitoringPaused(m_snapshot) && !suspended && online);

    setTextColor(m_lastError, lastError.isEmpty() ? SettingsStyle::muted : SettingsStyle::danger);
    m_lastError->setText(lastError.isEmpty() ? QStringLiteral("None") : lastError.left(500));
    m_lastError->setToolTip(lastError.isEmpty() ? QString() :
                            QStringLiteral("<qt>%1</qt>").arg(m_lastError->text().toHtmlEscaped()));
}

void SettingsWindow::updateAccountButtons()
{
    const AccountConfig *acc = selectedAccount();
    const bool hasSelection = acc != nullptr;
    if (m_addAccount) {
        m_addAccount->setEnabled(!m_authorizationBusy);
    }
    if (m_editAccount) {
        m_editAccount->setEnabled(hasSelection && !m_authorizationBusy);
    }
    if (m_toggleAccount) {
        m_toggleAccount->setEnabled(hasSelection && !m_authorizationBusy);
        m_toggleAccount->setText((acc && !acc->enabled) ? QStringLiteral("Enable")
                                                        : QStringLiteral("Disable"));
    }
    if (m_checkAccount) {
        const bool paused = monitoringPaused(m_snapshot);
        const bool online = m_snapshot.value(QStringLiteral("online")).toBool(true);
        const bool suspended = m_snapshot.value(QStringLiteral("suspended")).toBool();
        m_checkAccount->setEnabled(hasSelection && acc->enabled && !paused && online
                                   && !suspended && !m_authorizationBusy);
    }
    if (m_reauthorize) {
        m_reauthorize->setEnabled(hasSelection && !m_authorizationBusy);
    }
    if (m_removeAccount) {
        m_removeAccount->setEnabled(hasSelection && !m_authorizationBusy);
    }
}

void SettingsWindow::updateIntervalHint()
{
    if (m_intervalHint && m_pollInterval) {
        m_decrease->setEnabled(m_pollInterval->value() > kMinPollIntervalMinutes);
        m_increase->setEnabled(m_pollInterval->value() < kMaxPollIntervalMinutes);
        m_intervalHint->setText(
            QStringLiteral("Every %1").arg(intervalDescription(m_pollInterval->value())));
    }
}

void SettingsWindow::checkNow()
{
    if (!m_snapshot.isEmpty())
        emit commandRequested({{"action", "check"}});
}

void SettingsWindow::togglePauseMonitoring()
{
    const bool paused = m_snapshot.value(QStringLiteral("pollingPaused"))
                            .toBool(m_snapshot.value(QStringLiteral("paused")).toBool());
    emit commandRequested({{QStringLiteral("action"),
                            paused ? QStringLiteral("resume") : QStringLiteral("pause")}});
}

void SettingsWindow::togglePausePubSub()
{
    const bool pubsubPaused = m_snapshot.value(QStringLiteral("pubsubPaused")).toBool();
    emit commandRequested({{QStringLiteral("action"),
                            pubsubPaused ? QStringLiteral("pubsub_resume")
                                         : QStringLiteral("pubsub_pause")}});
}

void SettingsWindow::requestQuit()
{
    const bool pending = m_snapshot.value(QStringLiteral("pendingOperation")).toBool()
        || m_authorizationBusy;
    if (pending) {
        const bool confirmed = m_confirmQuit
            ? m_confirmQuit()
            : AccountDialogs::confirmAction(
                  this,
                  QStringLiteral("Quit khat"),
                  QStringLiteral("Quit khat while authorization is in progress?"),
                  QStringLiteral("The current Google sign-in attempt will be cancelled."),
                  QStringLiteral("Quit"));
        if (!confirmed) {
            return;
        }
    }
    emit commandRequested({{QStringLiteral("action"), QStringLiteral("quit")}});
}

QString SettingsWindow::selectedAccountId() const
{
    if (!m_accounts) {
        return QString();
    }
    const QTreeWidgetItem *item = m_accounts->currentItem();
    if (!item) {
        return QString();
    }
    return item->data(0, Qt::UserRole).toString();
}

const AccountConfig *SettingsWindow::selectedAccount() const
{
    const QString id = selectedAccountId();
    if (id.isEmpty()) {
        return nullptr;
    }
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        if (account.id == id) {
            return &account;
        }
    }
    return nullptr;
}

void SettingsWindow::editSelectedAccount()
{
    const AccountConfig *acc = selectedAccount();
    if (!acc) {
        return;
    }
    // Copy before opening the modal dialog: concurrent CLI updates may replace
    // m_remoteConfig.accounts inside applySnapshot() while exec() is nested.
    const AccountConfig original = *acc;
    QString defaultModeSummary;
    QString defaultTopic;
    QString defaultSub;
    for (const auto &entry : m_snapshot.value(QStringLiteral("states")).toArray()) {
        const auto st = entry.toObject();
        if (st.value(QStringLiteral("id")).toString() == original.id) {
            const QString mode = st.value(QStringLiteral("pubsubMode")).toString();
            defaultTopic = st.value(QStringLiteral("effectivePubSubTopic")).toString();
            defaultSub = st.value(QStringLiteral("effectivePubSubSubscription")).toString();
            if (mode == QLatin1String("relay")) {
                defaultModeSummary = QStringLiteral("Instant push: Automatic (default relay)");
            } else if (mode == QLatin1String("byok") && !defaultTopic.isEmpty()) {
                defaultModeSummary = QStringLiteral("Instant push: BYOK (%1)").arg(defaultTopic);
            } else if (mode == QLatin1String("off")) {
                defaultModeSummary = QStringLiteral("Instant push: Off (polling fallback active)");
            }
            break;
        }
    }
    AccountDialogs::AccountEditDialog dialog(original, defaultModeSummary, defaultTopic, defaultSub, this);
    if (dialog.exec() == QDialog::Accepted) {
        const bool stillExists = std::any_of(
            m_remoteConfig.accounts.cbegin(), m_remoteConfig.accounts.cend(),
            [&](const AccountConfig &entry) { return entry.id == original.id; });
        if (!stillExists) {
            showCommandError(QStringLiteral("This account was removed while editing."));
            return;
        }
        const QJsonObject patch = dialog.changedPatch();
        if (!patch.isEmpty()) {
            emit commandRequested({{QStringLiteral("action"), QStringLiteral("account_update")},
                                   {QStringLiteral("id"), original.id},
                                   {QStringLiteral("patch"), patch}});
        }
    }
}

void SettingsWindow::toggleSelectedAccount()
{
    const AccountConfig *acc = selectedAccount();
    if (!acc) {
        return;
    }
    emit commandRequested({{QStringLiteral("action"), QStringLiteral("account_update")},
                           {QStringLiteral("id"), acc->id},
                           {QStringLiteral("patch"), QJsonObject{{QStringLiteral("enabled"), !acc->enabled}}}});
}

void SettingsWindow::checkSelectedAccount()
{
    const QString id = selectedAccountId();
    if (id.isEmpty()) {
        return;
    }
    emit commandRequested({{QStringLiteral("action"), QStringLiteral("check")},
                           {QStringLiteral("id"), id}});
}

void SettingsWindow::removeSelectedAccount()
{
    if (m_snapshot.isEmpty()) {
        return;
    }
    const AccountConfig *acc = selectedAccount();
    if (!acc) {
        return;
    }
    // Copy before the modal dialog: concurrent CLI updates may reallocate
    // m_remoteConfig.accounts while confirmation is open.
    const QString accountId = acc->id;
    const QString labelText = acc->email.isEmpty() ? accountId : acc->email;
    const bool confirmed = m_confirmRemoval
        ? m_confirmRemoval(labelText)
        : AccountDialogs::confirmAction(
              this,
              QStringLiteral("Remove account"),
              QStringLiteral("Remove %1?").arg(labelText),
              QStringLiteral("This also deletes its local sync history."),
              QStringLiteral("Remove"));
    if (!confirmed)
        return;
    const bool stillExists = std::any_of(
        m_remoteConfig.accounts.cbegin(), m_remoteConfig.accounts.cend(),
        [&](const AccountConfig &entry) { return entry.id == accountId; });
    if (!stillExists) {
        showCommandError(QStringLiteral("This account was already removed."));
        return;
    }
    emit commandRequested({{"action", "remove"}, {"id", accountId}});
}
