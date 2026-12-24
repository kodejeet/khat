#include "ui/SettingsWindow.h"

#include "app/OpenUrl.h"
#include "config/ConfigStore.h"
#include "ui/AccountDelegate.h"
#include "ui/SettingsStyle.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QDateTime>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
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
using SettingsStyle::paintButton;
using SettingsStyle::paintWindowShell;
using SettingsStyle::snapRect;

namespace {
constexpr int kSidebarWidth = 190;
constexpr int kTitleBarHeight = 36;
constexpr int kWindowRadius = 12;
constexpr int kEdgeThickness = 6;
constexpr int kCornerSize = 12;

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

class DialogChromeFilter final : public QObject
{
public:
    explicit DialogChromeFilter(QMessageBox *dialog) : QObject(dialog), m_dialog(dialog) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_dialog) {
            if (event->type() == QEvent::Paint) {
                QPainter painter(m_dialog);
                paintWindowShell(painter, QRectF(m_dialog->rect()), 12.0, 0.0,
                                 m_dialog->isActiveWindow());
                return true;
            }
            if (event->type() == QEvent::MouseButtonPress) {
                auto *me = static_cast<QMouseEvent *>(event);
                if (me->button() == Qt::LeftButton && m_dialog->windowHandle()) {
                    m_dialog->windowHandle()->startSystemMove();
                    return true;
                }
            }
            return false;
        }

        if (auto *btn = qobject_cast<QPushButton *>(watched)) {
            if (event->type() == QEvent::Enter) {
                btn->setProperty("_khatHover", true);
                btn->update();
            } else if (event->type() == QEvent::Leave) {
                btn->setProperty("_khatHover", false);
                btn->update();
            } else if (event->type() == QEvent::Paint) {
                QPainter painter(btn);
                const bool destructive = btn->property("destructive").toBool();
                const bool enabled = btn->isEnabled();
                QFont f = btn->font();
                f.setWeight(QFont::DemiBold);
                applyCleanFont(f);
                paintButton(painter, btn->rect(), deviceScale(btn),
                            destructive ? SettingsStyle::ButtonRole::Destructive
                                        : SettingsStyle::ButtonRole::Secondary,
                            btn->text(), QIcon(), QSize(), f, enabled,
                            btn->property("_khatHover").toBool() && enabled,
                            btn->isDown() && enabled, btn->hasFocus() && enabled);
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QMessageBox *m_dialog;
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

void setTextColor(QLabel *label, QRgb color)
{
    auto palette = label->palette();
    palette.setColor(QPalette::WindowText, color);
    label->setPalette(palette);
}

QLabel *symbolLabel(Symbol symbol, QWidget *parent, int size = 17, QRgb color = SettingsStyle::muted)
{
    auto *result = new QLabel(parent);
    result->setFixedSize(size, size);
    result->setScaledContents(true);
    result->setPixmap(icon(symbol, color).pixmap(96, 96));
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
                        QWidget *action = nullptr)
{
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(32, 8, 32, 22);
    layout->setSpacing(4);
    auto *header = new QHBoxLayout;
    header->setSpacing(12);
    auto *heading = new QLabel(title, page);
    setTextScale(heading, 1.50, QFont::DemiBold, -0.35);
    heading->setMinimumHeight(34);
    header->addWidget(heading, 1, Qt::AlignVCenter);
    if (action)
        header->addWidget(action, 0, Qt::AlignVCenter);
    layout->addLayout(header);

    auto *sub = label(subtitle, page, true);
    setTextScale(sub, 0.93);
    layout->addWidget(sub);
    layout->addSpacing(14);
    return layout;
}

QVBoxLayout *groupLayout(QVBoxLayout *page)
{
    auto *group = new CardFrame;
    group->setObjectName(QStringLiteral("group"));
    auto *layout = new QVBoxLayout(group);
    // Reserve tiny bottom room for the card's soft ambient shadow while keeping rows balanced.
    layout->setContentsMargins(18, 3, 18, 6);
    layout->setSpacing(0);
    page->addWidget(group);
    return layout;
}

QHBoxLayout *groupRow(QVBoxLayout *group, Symbol symbol)
{
    if (group->count()) {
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
    // QScrollArea::setWidget() enables autoFillBackground(true) by default,
    // which paints an opaque square over the frameless window's bottom-right corner.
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

    // Pull high-resolution source art so the Devanagari glyph downsamples crisply.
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
            // Harmonize green softly toward the UI's muted sage while keeping dark ink crisp.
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
    // Subtracted 1-device-pixel top sheen & bottom shade matching other surfaces.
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
    setMinimumSize(620, 440);
    resize(760, 480);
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
        {kCornerSize, 0, qMax(0, w - 2 * kCornerSize), kEdgeThickness}, // Top
        {kCornerSize, h - kEdgeThickness, qMax(0, w - 2 * kCornerSize), kEdgeThickness}, // Bottom
        {0, kCornerSize, kEdgeThickness, qMax(0, h - 2 * kCornerSize)}, // Left
        {w - kEdgeThickness, kCornerSize, kEdgeThickness, qMax(0, h - 2 * kCornerSize)}, // Right
        {0, 0, kCornerSize, kCornerSize}, // Top-Left
        {w - kCornerSize, 0, kCornerSize, kCornerSize}, // Top-Right
        {0, h - kCornerSize, kCornerSize, kCornerSize}, // Bottom-Left
        {w - kCornerSize, h - kCornerSize, kCornerSize, kCornerSize}, // Bottom-Right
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

    // Integrated top drag strip matching GNOME's right-aligned button order (:minimize,maximize,close).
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
    m_addAccount = primaryAction(QStringLiteral("addAccountButton"),
                                 QStringLiteral("Add Account..."), Symbol::Add, page);
    auto *layout = pageLayout(page, QStringLiteral("Accounts"),
                              QStringLiteral("Each Gmail account syncs independently."), m_addAccount);
    m_accountMessage = label({}, page);
    m_accountMessage->setObjectName(QStringLiteral("accountMessage"));
    setTextScale(m_accountMessage, 0.91);
    m_accountMessage->setContentsMargins(2, 0, 2, 6);
    m_accountMessage->hide();
    layout->addWidget(m_accountMessage);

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
    m_accounts->setColumnWidth(1, 164);
    m_accounts->setItemDelegate(new AccountDelegate(m_accounts));
    m_accounts->hide();
    layout->addWidget(m_accounts, 1);

    auto *actions = new QHBoxLayout;
    actions->setContentsMargins(0, 6, 0, 0);
    actions->setSpacing(8);
    m_reauthorize = new ActionButton(ActionButton::Role::Secondary,
                                     icon(Symbol::Refresh, SettingsStyle::secondaryText),
                                     QStringLiteral("Reauthorize..."), page);
    m_reauthorize->setObjectName(QStringLiteral("reauthorizeButton"));
    m_removeAccount = new ActionButton(ActionButton::Role::Destructive,
                                       icon(Symbol::Trash, SettingsStyle::danger),
                                       QStringLiteral("Remove..."), page);
    m_removeAccount->setObjectName(QStringLiteral("removeAccountButton"));
    m_removeAccount->setProperty("destructive", true);
    for (auto *button : {m_reauthorize, m_removeAccount}) {
        button->hide();
        actions->addWidget(button);
    }
    actions->addStretch();
    layout->addLayout(actions);
    layout->addStretch();

    auto *privacyRow = new QHBoxLayout;
    privacyRow->setContentsMargins(2, 0, 0, 0);
    privacyRow->setSpacing(7);
    privacyRow->addWidget(symbolLabel(Symbol::Lock, page, 14, SettingsStyle::subtle), 0, Qt::AlignVCenter);
    auto *privacy = label(
        QStringLiteral("Gmail access is read-only. &nbsp; "
                       "<a style=\"color:#b4afa5; text-decoration:underline;\" "
                       "href=\"https://kodejeet.github.io/khat/privacy.html\">Privacy Policy</a>"),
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
                         const QString &description) {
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
        connect(control, &QCheckBox::toggled, this, &SettingsWindow::saveNotificationSettings);
        return control;
    };
    m_notificationsEnabled = addSwitch(
        QStringLiteral("notificationsEnabledCheck"), Symbol::Bell,
        QStringLiteral("Desktop notifications"), QStringLiteral("Show alerts for new mail."));
    m_showPreview = addSwitch(
        QStringLiteral("showPreviewCheck"), Symbol::Mail,
        QStringLiteral("Message preview"), QStringLiteral("Show a snippet of each message."));
    m_includeUpdates = addSwitch(
        QStringLiteral("includeUpdatesCheck"), Symbol::Activity,
        QStringLiteral("Updates category"), QStringLiteral("Include Gmail’s Updates tab."));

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

    m_settingsError = label({}, page);
    m_settingsError->setObjectName(QStringLiteral("settingsError"));
    setTextScale(m_settingsError, 0.90);
    m_settingsError->setContentsMargins(2, 6, 2, 0);
    m_settingsError->hide();
    layout->addWidget(m_settingsError);
    layout->addStretch();
    connect(m_pollInterval, &QSpinBox::valueChanged, this, &SettingsWindow::saveNotificationSettings);
    connect(m_pollInterval, &QSpinBox::valueChanged, this, &SettingsWindow::updateIntervalHint);
    return page;
}

QWidget *SettingsWindow::buildStatusPage()
{
    auto *page = new QWidget;
    m_checkNow = primaryAction(QStringLiteral("checkNowButton"),
                               QStringLiteral("Check now"), Symbol::Refresh, page);
    auto *layout = pageLayout(page, QStringLiteral("Status"),
                              QStringLiteral("Connection and sync activity across all accounts."), m_checkNow);
    auto *group = groupLayout(layout);
    auto addValue = [&](const QString &name, Symbol symbol, const QString &title) {
        auto *row = groupRow(group, symbol);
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
    m_connection = addValue(QStringLiteral("connectionValue"), Symbol::Activity,
                             QStringLiteral("Connection"));
    m_lastSync = addValue(QStringLiteral("lastSyncValue"), Symbol::Check,
                           QStringLiteral("Last successful sync"));
    m_nextCheck = addValue(QStringLiteral("nextCheckValue"), Symbol::Clock,
                            QStringLiteral("Next scheduled check"));
    m_lastError = addValue(QStringLiteral("lastErrorValue"), Symbol::Alert,
                            QStringLiteral("Last error"));
    layout->addStretch();
    connect(m_checkNow, &QPushButton::clicked, this, &SettingsWindow::checkNow);
    return page;
}

void SettingsWindow::setRemovalConfirmation(
    std::function<bool(const QString &accountEmail)> handler)
{
    m_confirmRemoval = std::move(handler);
}

void SettingsWindow::setAuthorizationBusy(bool busy)
{
    if (m_authorizationBusy == busy) {
        return;
    }
    m_authorizationBusy = busy;
    if (m_addAccount) {
        m_addAccount->setText(busy ? QStringLiteral("Authorizing...")
                                   : QStringLiteral("Add Account..."));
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

    // Schedule and connectivity updates should not reset the tree or an edit.
    const auto changed = [&](const char *key) {
        return previous.isUndefined()
            || previous.toObject().value(key) != config.toObject().value(key);
    };
    const bool accountsChanged = changed("accounts")
        || m_snapshot.value("states") != snapshot.value("states");
    const bool preferencesChanged = changed("notifications");
    const auto saveError = snapshot.value("notificationError").toString();
    m_snapshot = snapshot;
    setAuthorizationBusy(snapshot.value("busy").toBool());
    setAccountMessage(snapshot.value("message").toString(), snapshot.value("error").toBool());
    m_settingsError->setText(saveError);
    m_settingsError->setVisible(!saveError.isEmpty());
    if (preferencesChanged || !saveError.isEmpty())
        populateNotifications();
    if (accountsChanged)
        populateAccounts();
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

    m_notificationsEnabled->setChecked(notifications.enabled);
    m_pollInterval->setValue(notifications.pollIntervalMinutes);
    m_includeUpdates->setChecked(notifications.includeUpdates);
    m_showPreview->setChecked(notifications.showPreview);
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
        const QString label = hasName ? QStringLiteral("%1 <%2>").arg(name, account.email)
                                      : account.email;
        item->setText(0, label);
        item->setData(0, Qt::UserRole, account.id);
        item->setData(0, AccountDelegate::Title, hasName ? name : account.email);
        item->setData(0, AccountDelegate::Detail, hasName ? account.email : QString());
        item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(label.toHtmlEscaped()));

        const auto state = states.value(account.id);
        const auto error = state.value("error").toString();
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
        }
        item->setText(1, detail.isEmpty() ? status : status + ' ' + detail);
        item->setData(1, AccountDelegate::Title, status);
        item->setData(1, AccountDelegate::Detail, detail);
        item->setForeground(1, QColor(color));
        item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(item->text(1).toHtmlEscaped()));
        if (account.id == previousId) {
            selectedItem = item;
        }
    }

    const int count = m_accounts->topLevelItemCount();
    m_emptyAccounts->setVisible(count == 0);
    m_accounts->setVisible(count > 0);
    m_reauthorize->setVisible(count > 0);
    m_removeAccount->setVisible(count > 0);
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
    if (!push.isEmpty())
        connection += QStringLiteral(" · Pub/Sub · ") + push;
    m_connection->setText(connection);
    const bool running = m_snapshot.value("running").toBool();
    const bool checking = m_snapshot.value("checking").toBool();
    const bool online = m_snapshot.value("online").toBool(true);
    const qint64 next = m_snapshot.value("next").toInteger();
    if (!running)
        m_nextCheck->setText(QStringLiteral("Not running"));
    else if (next > 0)
        m_nextCheck->setText(formatEpoch(next));
    else if (running && !online)
        m_nextCheck->setText(QStringLiteral("Deferred until online"));
    else
        m_nextCheck->setText(QStringLiteral("Not scheduled"));
    m_checkNow->setText(checking ? QStringLiteral("Checking…") : QStringLiteral("Check now"));
    m_checkNow->setEnabled(running && !checking && online);

    setTextColor(m_lastError, lastError.isEmpty() ? SettingsStyle::muted : SettingsStyle::danger);
    m_lastError->setText(lastError.isEmpty() ? QStringLiteral("None") : lastError.left(500));
    m_lastError->setToolTip(lastError.isEmpty() ? QString() :
                            QStringLiteral("<qt>%1</qt>").arg(m_lastError->text().toHtmlEscaped()));
}

void SettingsWindow::updateAccountButtons()
{
    const bool hasSelection = !selectedAccountId().isEmpty();
    if (m_addAccount) {
        m_addAccount->setEnabled(!m_authorizationBusy);
    }
    if (m_reauthorize) {
        m_reauthorize->setEnabled(hasSelection && !m_authorizationBusy);
    }
    if (m_removeAccount) {
        m_removeAccount->setEnabled(hasSelection && !m_authorizationBusy);
    }
}

void SettingsWindow::saveNotificationSettings()
{
    if (m_snapshot.isEmpty())
        return;
    AppConfig config;
    config.notifications.enabled = m_notificationsEnabled->isChecked();
    config.notifications.pollIntervalMinutes = m_pollInterval->value();
    config.notifications.includeUpdates = m_includeUpdates->isChecked();
    config.notifications.showPreview = m_showPreview->isChecked();
    emit commandRequested({{"action", "notifications"},
                           {"notifications", appConfigToJson(config).value("notifications")}});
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

void SettingsWindow::removeSelectedAccount()
{
    if (m_snapshot.isEmpty()) {
        return;
    }
    const QString accountId = selectedAccountId();
    if (accountId.isEmpty()) {
        return;
    }

    QString email;
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        if (account.id == accountId) {
            email = account.email;
            break;
        }
    }
    const QString label = email.isEmpty() ? accountId : email;

    bool confirmed = false;
    if (m_confirmRemoval) {
        confirmed = m_confirmRemoval(label);
    } else {
        QMessageBox dialog(this);
        dialog.setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
        dialog.setAttribute(Qt::WA_TranslucentBackground);
        dialog.setAttribute(Qt::WA_NoSystemBackground);
        dialog.setPalette(palette());
        dialog.setStyleSheet(styleSheet());
        dialog.setWindowTitle(QStringLiteral("Remove account"));
        dialog.setTextFormat(Qt::PlainText);
        dialog.setText(QStringLiteral("Remove %1?").arg(label));
        dialog.setInformativeText(QStringLiteral("This also deletes its local sync history."));
        auto *chrome = new DialogChromeFilter(&dialog);
        dialog.installEventFilter(chrome);
        auto *remove = new QPushButton(QStringLiteral("Remove"));
        remove->setProperty("destructive", true);
        remove->setMinimumSize(84, 32);
        remove->setCursor(Qt::PointingHandCursor);
        dialog.addButton(remove, QMessageBox::DestructiveRole);
        auto *cancel = dialog.addButton(QMessageBox::Cancel);
        cancel->setIcon(QIcon());
        cancel->setMinimumSize(84, 32);
        cancel->setCursor(Qt::PointingHandCursor);
        remove->installEventFilter(chrome);
        cancel->installEventFilter(chrome);
        dialog.setDefaultButton(QMessageBox::Cancel);
        dialog.setContentsMargins(10, 10, 14, 12);
        dialog.exec();
        confirmed = dialog.clickedButton() == remove;
    }
    if (!confirmed)
        return;
    emit commandRequested({{"action", "remove"}, {"id", accountId}});
}
