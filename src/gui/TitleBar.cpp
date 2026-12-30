#include "TitleBar.h"
#include "core/ForkDataDir.h"
#include "ButtonStyles.h"
#include "AudioButtonIcon.h"
#include "RoundedMenu.h"
#include "BrandMark.h"
#include "FramelessMessageBox.h"
#include "FramelessMoveHelper.h"
#include "WindowChrome.h"
#include "GuardedSlider.h"
#include "MixerControlAvailability.h"
#include "PersistentDialog.h"
#include "RadioTabBar.h"
#include "ReleaseTagText.h"
#include "WindowCaptionButtons.h"
#include "core/NetworkDiagnostics.h"
#include "core/AppSettings.h"
#include "core/LogManager.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <QVBoxLayout>
#include <QDialog>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QKeySequence>
#include <QActionEvent>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QSizePolicy>
#include <QSlider>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QDesktopServices>
#include <QScreen>   // build 1084
#include <QUrl>
#include <QClipboard>
#include <QApplication>
#include <QTimer>
#include <QAbstractAnimation>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QWindow>
#include <QMenu>
#include <QSet>
#include <QWidgetAction>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <utility>
#include "core/VersionNumber.h"
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// Build 251 (operator, 10.11: the "PC Audio" pill looked too big, its shape
// with jagged, stretched pixels): a stylesheet border-radius is drawn without
// antialiasing, so this button paints itself.
// Build 254: variant F -- a flat button with a bar along its bottom edge.
// Build 256 (operator, 10.11): drawn like the radio tab on the left -- the
// tab's active background, a 1 px border and the 2 px bottom bar, both in the
// target's colour (green PC Audio, accent blue Codec). No focus ring after a
// click (that was the blue frame that came and went); keyboard focus only.
class PillButton : public QPushButton {
public:
    using QPushButton::QPushButton;

    void setPillColors(const QString& accentToken, const QString& textToken)
    {
        m_accent = accentToken;
        m_text = textToken;
        update();
    }

protected:
    void focusInEvent(QFocusEvent* ev) override
    {
        m_focusVisible = ev->reason() == Qt::TabFocusReason || ev->reason() == Qt::BacktabFocusReason
                         || ev->reason() == Qt::ShortcutFocusReason;
        QPushButton::focusInEvent(ev);
    }
    void focusOutEvent(QFocusEvent* ev) override
    {
        m_focusVisible = false;
        QPushButton::focusOutEvent(ev);
    }

    void paintEvent(QPaintEvent*) override
    {
        auto& theme = ThemeManager::instance();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        // Build 260 (operator's screenshots, 10.11): both buttons ARE
        // antialiased (their corner pixels carry intermediate colours); this one
        // looked stepped because its 1 px border was full-brightness green on a
        // tight 6 px corner, while the radio tab draws a dim border on 8 px
        // corners and keeps the bright colour for its bottom bar. Same recipe
        // here: radius 8, the border at ~55 % of the accent, the bar at 100 %.
        constexpr qreal kRadius = 8.0;
        constexpr qreal kBar = 2.0;
        const QColor accent = theme.color(this, m_accent);
        const QRectF body = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath shape;
        shape.addRoundedRect(body, kRadius, kRadius);
        QColor bg = theme.color(this, QStringLiteral("color.titlebar.tab.active.background"));
        if (underMouse() && isEnabled())
            bg = theme.color(this, QStringLiteral("color.titlebar.tab.hover"));
        if (isDown())
            bg = bg.darker(115);
        p.fillPath(shape, bg);
        // The bottom bar, edge to edge inside the rounded outline.
        p.save();
        p.setClipPath(shape);
        p.fillRect(QRectF(0, height() - kBar, width(), kBar), accent);
        p.restore();
        QColor border = accent;
        border.setAlphaF(0.55);
        p.setPen(QPen(m_focusVisible ? theme.color(this, QStringLiteral("color.border.accent")) : border,
                      m_focusVisible ? 2.0 : 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(shape);
        // Build 257 (operator, 10.11: "still no antialiasing, the radio tab
        // has it"): the text as the radio tab draws its name -- the theme's UI
        // family, a fractional size, weight 600 and an antialiased, unhinted
        // style -- instead of the button font forced to bold 10 px, which
        // Windows hints to the pixel grid (hard, stair-stepped glyphs).
        QFont f = theme.font(this, QStringLiteral("font.family.ui"));
        const qreal dpi = logicalDpiY() > 0 ? qreal(logicalDpiY()) : 96.0;
        f.setPointSizeF(10.5 * 72.0 / dpi);
        f.setWeight(QFont::DemiBold);
        f.setStyleStrategy(QFont::PreferAntialias);
        f.setHintingPreference(QFont::PreferNoHinting);
        p.setFont(f);
        p.setPen(theme.color(this, m_text));
        const QFontMetricsF fm(f);
        p.drawText(QRectF(0, 0, width(), height() - kBar), Qt::AlignCenter,
                   fm.elidedText(text(), Qt::ElideRight, width() - 6));
    }

private:
    QString m_accent = QStringLiteral("color.accent.success");
    QString m_text = QStringLiteral("color.text.primary");
    bool m_focusVisible = false;
};

constexpr const char* kTitleDragHandleProperty = "aetherTitleDragHandle";

// Stall timeout for the GitHub latest-release version check (#4688 §6).
constexpr int kTransferTimeoutMs = 15000;

// Build a 16×18 dock-side indicator: hollow rectangle (the main window)
// with a thin shaded strip flush against one inner wall, representing
// the applet panel docked on that side.  Visual language matches the
// pop-out icon's thin-strip-as-panel motif.
QPixmap buildDockSideIcon(const QWidget* widget, bool fillLeft, bool active)
{
    QPixmap pm(16, 18);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, false);
    const QColor stroke = ThemeManager::instance().color(
        widget, active ? QStringLiteral("color.titlebar.caption.glyph.hover")
                       : QStringLiteral("color.titlebar.caption.glyph"));
    p.setPen(QPen(stroke, 1));
    p.setBrush(Qt::NoBrush);
    // Outline 13×14: columns 1 and 14, rows 2 and 16.  Interior 12×13.
    p.drawRect(1, 2, 13, 14);
    // Shaded strip 4 px wide, spanning top-to-bottom of the outer rect
    // (rows 3–15 = full interior height), flush against the chosen wall:
    //   left  = cols 2–5
    //   right = cols 10–13
    if (fillLeft)
        p.fillRect(2,  3, 4, 13, stroke);
    else
        p.fillRect(10, 3, 4, 13, stroke);
    p.end();
    return pm;
}

// ANAN fork build 894: the both-sides indicator -- the dock-side icon's
// window with a strip against each wall (two side panels).
QPixmap buildDockBothIcon(const QWidget* widget, bool active)
{
    QPixmap pm(16, 18);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, false);
    const QColor stroke = ThemeManager::instance().color(
        widget, active ? QStringLiteral("color.titlebar.caption.glyph.hover")
                       : QStringLiteral("color.titlebar.caption.glyph"));
    p.setPen(QPen(stroke, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(1, 2, 13, 14);
    p.fillRect(2,  3, 4, 13, stroke);
    p.fillRect(10, 3, 4, 13, stroke);
    p.end();
    return pm;
}

// Build an 18×18 hamburger glyph: three 2 px bars, the conventional
// "application menu" mark.  One pixmap per common device pixel ratio, so the
// bars stay crisp when the window moves to a screen with another scale.
QIcon buildAppMenuIcon(const QWidget* widget)
{
    const QColor stroke = ThemeManager::instance().color(
        widget, QStringLiteral("color.titlebar.caption.glyph"));
    QIcon icon;
    for (const qreal dpr : {1.0, 2.0, 3.0}) {
        QPixmap pm(QSize(18, 18) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, false);
        for (const int y : {3, 8, 13})
            p.fillRect(QRectF(2, y, 14, 2), stroke);
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

// Build a 16×18 pop-out indicator: hollow square (the main waterfall
// window) on the left, with a smaller filled rectangle to its right
// representing the applet panel detached into its own window.  The
// filled area is 25% of the hollow square's interior so the relative
// sizing reads as "small floating window".
QPixmap buildPopOutIcon(const QWidget* widget, bool active)
{
    QPixmap pm(16, 18);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, false);
    const QColor stroke = ThemeManager::instance().color(
        widget, active ? QStringLiteral("color.titlebar.caption.glyph.hover")
                       : QStringLiteral("color.titlebar.caption.glyph"));
    p.setPen(QPen(stroke, 1));
    p.setBrush(Qt::NoBrush);
    // Main-window hollow rect on the left.  Same vertical extent as the
    // dock-side icons (rows 2–16, 14 tall outline) so all three icons line
    // up; horizontally narrower since the popped-out strip lives outside.
    p.drawRect(1, 2, 8, 14);
    // Popped-out applet — 4 px wide strip spanning the full top-to-bottom
    // height of the outer hollow rect (rows 3–15).  Positioned outside the
    // hollow with a 2 px gap (columns 10 and 11) so the detachment reads.
    p.fillRect(12, 3, 4, 13, stroke);
    p.end();
    return pm;
}

// ── Audio-cluster icons ─────────────────────────────────────────────────────

}

TitleBar::TitleBar(QWidget* parent)
    : QWidget(parent)
{
    AetherSDR::theme::setContainer(this, QStringLiteral("titlebar"));
    setFixedHeight(kHeight);
    applyBarStyle();
    // MainWindow's window-wide `QWidget { background-color: … }` rule gives
    // every plain QWidget container a styled background in the window colour.
    // While the bar was that same colour nobody could see it; with the bar
    // painting its own fill, the drag gutter, the audio cluster and the empty
    // tab viewport each showed up as a dark slab.  Scoped by object name, not
    // by type, because the discovery popover and the bar's menus are
    // descendants too and must keep their own panels.
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        this,
        QStringLiteral(
            "QWidget#titleBarDragGutter, QWidget#titleBarAudioCluster,"
            " QScrollArea#radioTabScroller, QWidget#radioTabHost,"
            " QScrollArea#radioTabScroller > QWidget#qt_scrollarea_viewport"
            " { background: transparent; }"));

    m_hbox = new QHBoxLayout(this);
    m_hbox->setContentsMargins(16, 0, 16, 0);
    m_hbox->setSpacing(16);

    auto makeDragGutter = [this]() {
        auto* gutter = new QWidget(this);
        gutter->setObjectName(QStringLiteral("titleBarDragGutter"));
        gutter->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        gutter->setMinimumWidth(0);
        markDragHandle(gutter);
        return gutter;
    };

    // Keep the identity/status cluster anchored on the left, immediately after
    // the menu bar once it is inserted via setMenuBar().

    // ── Radio-link (discovery heartbeat) state ──────────────────────────────
    // There is no separate heartbeat lamp any more: the active radio tab's own
    // status dot carries it.  One dot answers both "which radio is this" and
    // "is its link alive", which is where the operator is already looking — and
    // it retires an indicator whose meaning had to be learned from a tooltip.
    //
    // The state machine below is unchanged; only its output moved.  That
    // matters because two of its rules are safety-critical and easy to lose in
    // a re-implementation: three missed beats is the alarm threshold, and the
    // alarm holds SOLID red when blinking is disabled rather than going quiet.

    // Load persisted blink preference (default: enabled)
    m_blinkEnabled = AppSettings::instance()
        .value("HeartbeatBlinkEnabled", "True").toString() == "True";

    // ── 2. Brand ────────────────────────────────────────────────────────────
    m_brand = new BrandMark(this);
    markDragHandle(m_brand);
    // Build 1084: a click opens the GitHub page question; a drag still
    // moves the window. Build 1085 (operator): no tooltip -- it got in the way.
    // Build 1087 (operator): the pointing hand, as on the buttons next to it.
    m_brand->setCursor(Qt::PointingHandCursor);
    m_hbox->addWidget(m_brand);

    // Hidden until UpdateChecker finds a newer release (RFC #5304).
    m_updateBadge = new QPushButton(QStringLiteral("UPDATE"), this);
    m_updateBadge->setObjectName(QStringLiteral("updateAvailableBadge"));
    m_updateBadge->setFlat(true);
    m_updateBadge->setFixedHeight(20);
    m_updateBadge->setCursor(Qt::PointingHandCursor);
    ThemeManager::instance().applyStyleSheet(
        m_updateBadge,
        QStringLiteral(
            "QPushButton { color: {{color.accent}}; border: 1px solid {{color.accent}};"
            " border-radius: 3px; background: transparent; font-size: 9px;"
            " font-weight: bold; padding: 0px 5px; }"
            "QPushButton:hover { background: {{color.titlebar.tab.active.background}}; }"));
    m_updateBadge->setAccessibleName(QStringLiteral("AetherSDR update available"));
    m_updateBadge->hide();
    connect(m_updateBadge, &QPushButton::clicked, this, &TitleBar::updateBadgeClicked);
    m_hbox->addWidget(m_updateBadge);

    // The menu bar (Linux/Windows only — macOS puts it in the system bar) is
    // inserted here by setMenuBar(), after the brand and the UPDATE badge.
    m_menuBarSlot = m_hbox->count();

    // ── 3. Radio tabs ───────────────────────────────────────────────────────
    m_radioTabs = new RadioTabBar(this);
    m_radioTabs->setPulseEnabled(m_blinkEnabled);
    connect(m_radioTabs, &RadioTabBar::radioActivated,
            this, &TitleBar::radioTabActivated);
    connect(m_radioTabs, &RadioTabBar::connectManuallyRequested,
            this, &TitleBar::connectManuallyRequested);
    // Right-click a tab to toggle the blink, as the old heartbeat lamp did.
    // The View menu keeps its checkbox; both route through setBlinkEnabled().
    m_radioTabs->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_radioTabs, &QWidget::customContextMenuRequested,
            this, [this](const QPoint& pos) {
        // Heap-allocate with WA_DeleteOnClose so the menu outlives this lambda.
        // popup() not exec(): exec() spins a nested event loop, which can let
        // network/connection events run out of order while the menu is open.
        QMenu* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        QAction* blinkAction = menu->addAction("Blink status indicator");
        blinkAction->setCheckable(true);
        blinkAction->setChecked(m_blinkEnabled);
        connect(blinkAction, &QAction::triggered, this, [this](bool checked) {
            setBlinkEnabled(checked);
        });
        menu->popup(m_radioTabs->mapToGlobal(pos));
    });
    m_hbox->addWidget(m_radioTabs);

    m_experimentalRadioLabel = new QLabel(QStringLiteral("EXPERIMENTAL"));
    m_experimentalRadioLabel->setObjectName(QStringLiteral("experimentalRadioBadge"));
    m_experimentalRadioLabel->setFixedHeight(20);
    m_experimentalRadioLabel->setAlignment(Qt::AlignCenter);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        m_experimentalRadioLabel,
        "QLabel { color: {{color.accent.warning}}; border: 1px solid "
        "{{color.accent.warning}}; border-radius: 3px; background: transparent; "
        "font-size: 9px; font-weight: bold; padding: 0px 5px; }");
    m_experimentalRadioLabel->setAccessibleName(
        QStringLiteral("Experimental radio support"));
    markDragHandle(m_experimentalRadioLabel);
    m_experimentalRadioLabel->hide();
    m_hbox->addWidget(m_experimentalRadioLabel);

    // ANAN fork build 1064 (operator, 14.12: two copies, each with its own
    // transceiver): the settings profile this copy runs on (--profile NAME),
    // so the two windows are told apart at a glance. Only for a profile.
    if (const QString profile = AetherSDR::settingsProfileName(); !profile.isEmpty()) {
        auto* profileLabel = new QLabel(profile);
        profileLabel->setObjectName(QStringLiteral("settingsProfileBadge"));
        profileLabel->setFixedHeight(20);
        profileLabel->setAlignment(Qt::AlignCenter);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            profileLabel,
            "QLabel { color: {{color.accent.success}}; border: 1px solid "
            "{{color.accent.success}}; border-radius: 3px; background: transparent; "
            "font-size: 11px; font-weight: bold; padding: 0px 5px; }");
        profileLabel->setToolTip(QStringLiteral("Settings profile: %1")
                                     .arg(QDir::toNativeSeparators(AetherSDR::settingsProfileDir())));
        profileLabel->setAccessibleName(QStringLiteral("Settings profile ") + profile);
        markDragHandle(profileLabel);
        m_hbox->addWidget(profileLabel);
    }

    // multiFLEX rides alongside the tabs: it describes the same radio session
    // the active tab names.
    m_mfBtn = new QPushButton("multiFLEX");
    m_mfBtn->setFlat(true);
    ThemeManager::instance().applyStyleSheet(
        m_mfBtn,
        QStringLiteral(
            "QPushButton { color: {{color.accent.success}}; font-size: 11px;"
            " font-weight: bold; border: 1px solid {{color.accent.success}};"
            " border-radius: 4px; background: transparent; padding: 0px 3px; }"
            "QPushButton:hover { background: {{color.titlebar.tab.active.background}}; }"));
    m_mfBtn->setVisible(false);
    m_mfBtn->setCursor(Qt::PointingHandCursor);
    m_mfBtn->setAccessibleName("multiFLEX status");
    connect(m_mfBtn, &QPushButton::clicked, this, &TitleBar::multiFlexClicked);
    m_hbox->addWidget(m_mfBtn);

    // ANAN-100D port: the radio link status in words (see setLinkStatus()).
    m_linkStatusBtn = new QPushButton(this);
    m_linkStatusBtn->setObjectName(QStringLiteral("linkStatus"));
    m_linkStatusBtn->setFlat(true);
    m_linkStatusBtn->setFixedHeight(22);
    m_linkStatusBtn->setCursor(Qt::PointingHandCursor);
    m_linkStatusBtn->setFocusPolicy(Qt::TabFocus);
    m_linkStatusBtn->setAccessibleName(QStringLiteral("Radio connection status"));
    connect(m_linkStatusBtn, &QPushButton::clicked, this, &TitleBar::linkStatusClicked);
    m_hbox->addWidget(m_linkStatusBtn);
    setLinkStatus(QStringLiteral("Searching for radio…"), LinkTone::Busy);

    // ── 4. Spacer ───────────────────────────────────────────────────────────
    m_hbox->addWidget(makeDragGutter(), 1);

    // ── 5. Audio cluster ────────────────────────────────────────────────────
    // Grouped into its own container so the bar's 16 px inter-group gap applies
    // between the cluster and the spacer, while the controls *inside* it keep
    // the tighter 8 px rhythm the instrument UI uses everywhere else.
    auto* audioCluster = new QWidget(this);
    audioCluster->setObjectName(QStringLiteral("titleBarAudioCluster"));
    audioCluster->setAccessibleName(QStringLiteral("Audio controls"));
    auto* audio = new QHBoxLayout(audioCluster);
    audio->setContentsMargins(0, 0, 0, 0);
    audio->setSpacing(8);
    // ANAN-100D port: the audio cluster is NOT a drag handle any more -- the
    // hand (and window drag) is confined to the free band in the middle of the
    // bar; from the PC Audio / Codec pill rightwards nothing moves the window.

    m_otherTxLabel = new QLabel();
    ThemeManager::instance().applyStyleSheet(
        m_otherTxLabel,
        QStringLiteral(
            "QLabel { background: {{color.titlebar.otherTx.background}};"
            " color: {{color.accent.danger}}; font-size: 12px; font-weight: bold;"
            " border-radius: 3px; padding: 2px 8px; }"));
    m_otherTxLabel->setVisible(false);
    markDragHandle(m_otherTxLabel);
    audio->addWidget(m_otherTxLabel);

    // ── PC Audio + Master Vol + HP Vol ──────────────────────────────────────
    auto& s = AppSettings::instance();

    // ── Transmit timer ──────────────────────────────────────────────────────
    // (The Pan Lock button that used to sit here was removed with #4116's
    // per-pan Center Lock.)
    // Bright-green (network-status green), square-outlined elapsed timer that
    // runs while the operator is keyed (MOX/PTT/VOX — never TCI/DAX). Hidden
    // when idle; setOperatorTransmitting() drives show/hold/fade. Sits to the
    // left of the PC Audio button.
    m_txTimerLabel = new QLabel(QStringLiteral("0:00"));
    m_txTimerLabel->setObjectName(QStringLiteral("txTimerLabel"));
    m_txTimerLabel->setFixedHeight(22);
    m_txTimerLabel->setMinimumWidth(52);
    m_txTimerLabel->setAlignment(Qt::AlignCenter);
    ThemeManager::instance().applyStyleSheet(
        m_txTimerLabel,
        QStringLiteral(
            "QLabel { color: {{color.accent.success}};"
            " border: 1px solid {{color.accent.success}}; border-radius: 3px;"
            " background: transparent; font-size: 11px; font-weight: bold;"
            " padding: 0px 4px; }"));
    m_txTimerLabel->setToolTip(QStringLiteral("Transmit timer — elapsed key-down time"));
    m_txTimerLabel->setAccessibleName(QStringLiteral("Transmit timer"));
    m_txTimerLabel->setAccessibleDescription(
        QStringLiteral("Elapsed transmit time while keyed (MOX/PTT/VOX)"));
    markDragHandle(m_txTimerLabel);
    // Opacity effect powers the 15s-hold → fade-out on unkey.
    m_txTimerOpacity = new QGraphicsOpacityEffect(m_txTimerLabel);
    m_txTimerOpacity->setOpacity(1.0);
    m_txTimerLabel->setGraphicsEffect(m_txTimerOpacity);
    // Keep the slot reserved while idle so the cluster's size hint never
    // changes.  The settled row does not move (the drag gutter absorbs the
    // 52+8 px), but hiding the label made the nested cluster re-lay its
    // children inside its old rect for one pass, flicking PC Audio and
    // everything right of it left for a frame before m_hbox caught up (#6455).
    {
        QSizePolicy sp = m_txTimerLabel->sizePolicy();
        sp.setRetainSizeWhenHidden(true);
        m_txTimerLabel->setSizePolicy(sp);
    }
    m_txTimerLabel->setVisible(false);   // idle: not displayed
    audio->addWidget(m_txTimerLabel);
    // The speaker icon sits inset in its 22 px button, so the gap to its right
    // reads ~3 px wider than the layout's 8 px; match it on the timer side.
    audio->addSpacing(3);

    // 5 Hz tick that repaints the elapsed time while keyed.
    m_txTimerTick = new QTimer(this);
    m_txTimerTick->setInterval(200);   // 5Hz so the displayed second tracks the
                                       // true elapsed time within ~200ms
    connect(m_txTimerTick, &QTimer::timeout, this, [this]() { updateTxTimerText(); });

    // 15s post-unkey hold, then fade the label out.
    m_txTimerHoldTimer = new QTimer(this);
    m_txTimerHoldTimer->setSingleShot(true);
    m_txTimerHoldTimer->setInterval(15'000);
    connect(m_txTimerHoldTimer, &QTimer::timeout, this, [this]() {
        m_txTimerFade->stop();
        m_txTimerOpacity->setOpacity(1.0);
        m_txTimerFade->setStartValue(1.0);
        m_txTimerFade->setEndValue(0.0);
        m_txTimerFade->start();
    });

    // Fade-out animation; hides the label once fully transparent.
    m_txTimerFade = new QPropertyAnimation(m_txTimerOpacity, "opacity", this);
    m_txTimerFade->setDuration(800);
    connect(m_txTimerFade, &QPropertyAnimation::finished, this, [this]() {
        if (m_txTimerOpacity->opacity() <= 0.01) {
            m_txTimerLabel->setVisible(false);
            // Reset so the retained slot returns to its normal width after an
            // over longer than an hour (H:MM:SS).
            m_txTimerLabel->setText(QStringLiteral("0:00"));
        }
    });

    // Volume target pill (ANAN-100D port): "PC Audio" <-> "Codec". It picks
    // what the speaker icon and the volume slider beside it control; both
    // targets keep their own level and mute.
    m_pcBtn = new PillButton("PC Audio");
    m_pcBtn->setObjectName(QStringLiteral("pcAudioBtn"));
    m_pcBtn->setCheckable(true);
    m_pcBtn->setChecked(true);   // PC audio itself stays on (required here)
    // Build 251: a third smaller (was 78 x 24), painted (PillButton).
    // Build 253 (operator, 10.11): +15 %, text too (52 x 16, 9 px before).
    // Build 256: the frame +10 % (60 x 18), the text unchanged.
    m_pcBtn->setFixedHeight(20);
    m_pcBtn->setFixedWidth(66);
    m_pcBtn->setFocusPolicy(Qt::TabFocus);
    m_pcBtn->setAttribute(Qt::WA_Hover, true);
    m_pcBtn->setCursor(Qt::PointingHandCursor);
    m_pcBtn->setAccessibleName("Volume target");
    m_pcBtn->setAccessibleDescription(
        "Switch the volume control between the computer (PC Audio) and the radio's codec");
    m_codecTarget = s.value("VolumeTarget", "PC").toString() == QLatin1String("Codec");
    m_pcVolume = s.value("MasterVolume", "1").toInt();
    m_codecVolume = std::clamp(s.value("CodecVolume", 1).toInt(), 0, 100);
    m_codecMuted = s.value("CodecMuted", "False").toString() == QLatin1String("True");
    connect(m_pcBtn, &QPushButton::clicked, this, [this] {
        QSignalBlocker b(m_pcBtn);
        m_pcBtn->setChecked(true);
        m_codecTarget = !m_codecTarget;
        auto& ss = AppSettings::instance();
        ss.setValue("VolumeTarget", m_codecTarget ? "Codec" : "PC");
        ss.save();
        applyVolumeTarget();
    });
    audio->addWidget(m_pcBtn);

    // 64 px track, 3 px groove, 10 px knob — the bar's own slider metrics,
    // narrower and thinner than the app-wide default so two of them fit next to
    // the tabs without crowding.
    const QString barSliderStyle = QStringLiteral(
        "QSlider::groove:horizontal { background: {{color.slider.background}};"
        " height: 3px; border-radius: 1px; }"
        "QSlider::handle:horizontal { background: {{color.slider.handle}};"
        " width: 10px; height: 10px; margin: -4px 0; border-radius: 5px; }"
        "QSlider::sub-page:horizontal { background: {{color.accent}};"
        " border-radius: 1px; }");
    // JetBrains Mono for the numeric readouts — the house mono face for any
    // value the operator reads rather than reads *about*.
    const QString barValueStyle = QStringLiteral(
        "QLabel { color: {{color.text.secondary}}; font-size: 11px; background: transparent;"
        " font-family: \"{{font.family.mono}}\", \"JetBrains Mono\", monospace; }");
    const QString iconBtnStyle = QStringLiteral(
        "QPushButton { background: transparent; border: none; padding: 0;"
        " border-radius: 4px; }"
        "QPushButton:hover { background: {{color.titlebar.tab.hover}}; }"
        "QPushButton:focus { border: 1px solid {{color.border.accent}}; }");

    // Line-out volume (click icon to mute/unmute)
    m_speakerBtn = new QPushButton;
    m_speakerBtn->setFixedSize(22, 22);
    m_speakerBtn->setCheckable(true);
    m_speakerBtn->setCursor(Qt::PointingHandCursor);
    // Tab-only focus: a click mutes, it does not leave the accent ring
    // painted around the icon afterwards.  The ring is kept for keyboard
    // navigation, where it is the only thing showing where focus sits.
    m_speakerBtn->setFocusPolicy(Qt::TabFocus);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_speakerBtn, iconBtnStyle);
    m_speakerBtn->setToolTip("Click to mute/unmute line out");
    m_speakerBtn->setAccessibleName("Line out mute");
    m_speakerBtn->setAccessibleDescription("Mute or unmute line out speaker audio");
    applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, false);
    connect(m_speakerBtn, &QPushButton::toggled, this, [this](bool muted) {
        applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, muted);
        if (m_codecTarget) {
            m_codecMuted = muted;
            auto& ss = AppSettings::instance();
            ss.setValue("CodecMuted", muted ? "True" : "False");
            ss.save();
            emit codecMuteChanged(muted);
            return;
        }
        m_pcMuted = muted;
        emit lineoutMuteChanged(muted);
    });
    audio->addWidget(m_speakerBtn);

    m_masterSlider = new GuardedSlider(Qt::Horizontal);
    m_masterSlider->setRange(0, 100);
    int savedVol = s.value("MasterVolume", "1").toInt();
    m_masterSlider->setValue(savedVol);
    m_masterSlider->setFixedWidth(64);
    m_masterSlider->setFixedHeight(16);
    m_masterSlider->setCursor(Qt::ArrowCursor);   // not the cluster's drag hand
    m_masterSlider->setAccessibleName("Master volume");
    m_masterSlider->setAccessibleDescription("Line out volume level, 0 to 100 percent");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_masterSlider, barSliderStyle);
    audio->addWidget(m_masterSlider);

    m_masterLabel = new QLabel(QString::number(savedVol));
    m_masterLabel->setFixedWidth(24);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_masterLabel, barValueStyle);
    m_masterLabel->setAlignment(Qt::AlignCenter);
    audio->addWidget(m_masterLabel);

    connect(m_masterSlider, &QSlider::valueChanged, this, [this](int v) {
        m_masterLabel->setText(QString::number(v));
        if (m_codecTarget) {
            m_codecVolume = v;
            auto& ss = AppSettings::instance();
            ss.setValue("CodecVolume", v);
            ss.save();
            emit codecVolumeChanged(v);
            return;
        }
        m_pcVolume = v;
        emit masterVolumeChanged(v);
    });
    applyVolumeTarget();

    // Headphone volume (click icon to mute/unmute)
    m_headphoneBtn = new QPushButton;
    m_headphoneBtn->setFixedSize(22, 22);
    m_headphoneBtn->setCheckable(true);
    m_headphoneBtn->setCursor(Qt::PointingHandCursor);
    // Tab-only focus — see the line-out button above.
    m_headphoneBtn->setFocusPolicy(Qt::TabFocus);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_headphoneBtn, iconBtnStyle);
    m_headphoneBtn->setToolTip("Click to mute/unmute headphones");
    m_headphoneBtn->setAccessibleName("Headphone mute");
    m_headphoneBtn->setAccessibleDescription("Mute or unmute headphone audio");
    applyAudioIcon(m_headphoneBtn, AudioIcon::Headphone, false);
    connect(m_headphoneBtn, &QPushButton::toggled, this, [this](bool muted) {
        applyAudioIcon(m_headphoneBtn, AudioIcon::Headphone, muted);
        emit headphoneMuteChanged(muted);
    });
    audio->addWidget(m_headphoneBtn);

    m_hpSlider = new GuardedSlider(Qt::Horizontal);
    m_hpSlider->setRange(0, 100);
    m_hpSlider->setValue(1);   // build 268: every volume starts at 1
    m_hpSlider->setFixedWidth(64);
    m_hpSlider->setFixedHeight(16);
    m_hpSlider->setCursor(Qt::ArrowCursor);   // not the cluster's drag hand
    m_hpSlider->setAccessibleName("Headphone volume");
    m_hpSlider->setAccessibleDescription("Headphone volume level, 0 to 100 percent");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_hpSlider, barSliderStyle);
    audio->addWidget(m_hpSlider);

    m_hpLabel = new QLabel("50");
    m_hpLabel->setFixedWidth(24);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_hpLabel, barValueStyle);
    m_hpLabel->setAlignment(Qt::AlignCenter);
    audio->addWidget(m_hpLabel);

    connect(m_hpSlider, &QSlider::valueChanged, this, [this](int v) {
        m_hpLabel->setText(QString::number(v));
        emit headphoneVolumeChanged(v);
    });
    // ANAN-100D port: no separate headphone level here (operator, 29.10) --
    // the radio's phones follow the Codec volume. The widgets stay (state,
    // automation snapshot) but are never shown.
    m_headphoneBtn->setVisible(false);
    m_hpSlider->setVisible(false);
    m_hpLabel->setVisible(false);

    m_hbox->addWidget(audioCluster);

    // ── Dock-side selectors + our own caption controls ──────────────────────
    // Leads the dock trio and hides with it (minimal mode, panel hidden) —
    // left as a local it dangled alone at the end of the bar.
    m_dockSep = new QFrame;
    m_dockSep->setFixedSize(1, 20);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_dockSep, "QFrame { background: {{color.background.2}}; border: none; }");
    m_hbox->addWidget(m_dockSep);

    // ANAN fork build 465 (operator, 16.11): the dock trio and the caption
    // buttons as one group on an even pitch, packed so that a fourth caption
    // button (minimal mode) fits in the group's old width: 3 x 28 px labels +
    // 3 x 16 px gaps + 112 px of caption buttons = 244 px = 7 x 34 + 6 x 1.
    constexpr int kRightCell = 34;
    constexpr int kRightGap = 1;
    auto* rightGroup = new QWidget(this);
    rightGroup->setObjectName(QStringLiteral("titleBarRightGroup"));
    auto* rightLayout = new QHBoxLayout(rightGroup);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(kRightGap);

    const QString dockLblStyle = QStringLiteral(
        "QLabel { padding: 0 6px; border-radius: 4px; background: transparent; }"
        "QLabel:hover { background: {{color.titlebar.caption.hover}}; }");

    // Dock-side selectors (applet panel left vs right of the panadapter).
    // Click is wired via eventFilter() like the min/max/close trio.
    m_dockLeftLbl = new QLabel;
    m_dockLeftLbl->setObjectName(QStringLiteral("appletDockLeftBtn"));
    m_dockLeftLbl->setFixedHeight(24);
    m_dockLeftLbl->setAlignment(Qt::AlignCenter);
    m_dockLeftLbl->setCursor(Qt::PointingHandCursor);
    m_dockLeftLbl->setToolTip("Dock applet panel to the left of the panadapter");
    m_dockLeftLbl->setAccessibleName(tr("Dock applet panel left"));
    m_dockLeftLbl->setAccessibleDescription(
        tr("Move the applet panel to the left of the panadapter, or hide it "
           "if it is already docked there"));
    ThemeManager::instance().applyStyleSheet(m_dockLeftLbl, dockLblStyle);
    m_dockLeftLbl->setPixmap(
        buildDockSideIcon(m_dockLeftLbl, /*fillLeft=*/true, /*active=*/false));
    m_dockLeftLbl->installEventFilter(this);
    m_dockLeftLbl->setFixedWidth(kRightCell);   // build 465
    rightLayout->addWidget(m_dockLeftLbl);

    m_dockRightLbl = new QLabel;
    m_dockRightLbl->setObjectName(QStringLiteral("appletDockRightBtn"));
    m_dockRightLbl->setFixedHeight(24);
    m_dockRightLbl->setAlignment(Qt::AlignCenter);
    m_dockRightLbl->setCursor(Qt::PointingHandCursor);
    m_dockRightLbl->setToolTip("Dock applet panel to the right of the panadapter");
    m_dockRightLbl->setAccessibleName(tr("Dock applet panel right"));
    m_dockRightLbl->setAccessibleDescription(
        tr("Move the applet panel to the right of the panadapter, or hide it "
           "if it is already docked there"));
    ThemeManager::instance().applyStyleSheet(m_dockRightLbl, dockLblStyle);
    m_dockRightLbl->setPixmap(
        buildDockSideIcon(m_dockRightLbl, /*fillLeft=*/false, /*active=*/true));
    m_dockRightLbl->installEventFilter(this);
    m_dockRightLbl->setFixedWidth(kRightCell);   // build 465
    rightLayout->addWidget(m_dockRightLbl);

    // ANAN fork build 894: both sides (two side panels); shown only with
    // Appearance > "Show 2 Side Panels".
    m_dockBothLbl = new QLabel;
    m_dockBothLbl->setObjectName(QStringLiteral("appletDockBothBtn"));
    m_dockBothLbl->setFixedHeight(24);
    m_dockBothLbl->setAlignment(Qt::AlignCenter);
    m_dockBothLbl->setCursor(Qt::PointingHandCursor);
    m_dockBothLbl->setToolTip(QStringLiteral(
        "Two applet panels, one on each side of the panadapter\n"
        "(drag a tile's title bar to move it to the other panel)"));
    m_dockBothLbl->setAccessibleName(tr("Applet panels on both sides"));
    ThemeManager::instance().applyStyleSheet(m_dockBothLbl, dockLblStyle);
    m_dockBothLbl->setPixmap(buildDockBothIcon(m_dockBothLbl, false));
    m_dockBothLbl->installEventFilter(this);
    m_dockBothLbl->setFixedWidth(kRightCell);
    m_dockBothLbl->setVisible(false);
    rightLayout->addWidget(m_dockBothLbl);

    m_popOutLbl = new QLabel;
    m_popOutLbl->setObjectName(QStringLiteral("appletPopOutBtn"));
    m_popOutLbl->setFixedHeight(24);
    m_popOutLbl->setAlignment(Qt::AlignCenter);
    m_popOutLbl->setCursor(Qt::PointingHandCursor);
    m_popOutLbl->setToolTip("Pop the applet panel out into its own window");
    m_popOutLbl->setAccessibleName(tr("Pop out applet panel"));
    m_popOutLbl->setAccessibleDescription(
        tr("Float the applet panel in its own window, or dock it back into "
           "the main window"));
    ThemeManager::instance().applyStyleSheet(m_popOutLbl, dockLblStyle);
    m_popOutLbl->setPixmap(buildPopOutIcon(m_popOutLbl, /*active=*/false));
    m_popOutLbl->installEventFilter(this);
    m_popOutLbl->setFixedWidth(kRightCell);   // build 465
    rightLayout->addWidget(m_popOutLbl);

    m_captionButtons = new WindowCaptionButtons(this);
    m_captionButtons->setButtonMetrics(kRightCell, kRightGap);   // build 465
    m_captionButtons->setMinimalButtonVisible(true);
    rightLayout->addWidget(m_captionButtons);
    m_hbox->addWidget(rightGroup);

    if (m_captionButtons) {
        // Build 465: the arrow before "minimize" -- minimal mode on / off.
        connect(m_captionButtons, &WindowCaptionButtons::minimalRequested,
                this, &TitleBar::minimalModeRequested);
        connect(m_captionButtons, &WindowCaptionButtons::minimizeRequested,
                this, [this]() {
                    if (auto* w = window()) w->showMinimized();
                });
        connect(m_captionButtons, &WindowCaptionButtons::maximizeRestoreRequested,
                this, [this]() {
                    if (m_minimalMode) {
                        emit minimalModeWindowedExitRequested();
                        return;
                    }
                    if (auto* w = window()) {
                        if (w->isMaximized()) w->showNormal();
                        else                  w->showMaximized();
                    }
                });
        connect(m_captionButtons, &WindowCaptionButtons::closeRequested,
                this, [this]() {
                    if (auto* w = window()) w->close();
                });
    }

    // Painter-drawn icons don't ride ThemeManager's stylesheet re-apply, so
    // repaint them explicitly when the palette changes.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        applyBarStyle();
        if (m_appMenuBtn) m_appMenuBtn->setIcon(buildAppMenuIcon(m_appMenuBtn));
        applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, m_speakerBtn->isChecked());
        applyAudioIcon(m_headphoneBtn, AudioIcon::Headphone, m_headphoneBtn->isChecked());
        setAppletDockState(m_appletPanelVisible, m_appletPanelDockedLeft);
        setAppletFloating(m_appletPanelFloating);
    });
}

void TitleBar::applyBarStyle()
{

    // Painted, not styled.  The old `TitleBar { background: … }` rule never
    // matched — the class is namespaced and a bare QWidget subclass also needs
    // WA_StyledBackground — so the bar never drew its fill or border at all.
    // A painted fill is also the cheapest bar there is: no style-engine pass
    // on each repaint, and a pre-composited opaque colour lets the bar skip
    // repainting the window behind it.
    auto& theme = AetherSDR::ThemeManager::instance();
    const QColor under = theme.color(this, QStringLiteral("color.background.app"));
    auto over = [&under](const QColor& c) {
        const qreal a = c.alphaF();
        return QColor::fromRgbF(c.redF() * a + under.redF() * (1.0 - a),
                                c.greenF() * a + under.greenF() * (1.0 - a),
                                c.blueF() * a + under.blueF() * (1.0 - a));
    };
    m_barFill = over(theme.color(this, QStringLiteral("color.titlebar.background")));
    m_barBorder = over(theme.color(this, QStringLiteral("color.titlebar.border")));
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    update();
}

void TitleBar::paintEvent(QPaintEvent* ev)
{
    QPainter p(this);
    const QRect dirty = ev->rect();
    p.fillRect(dirty, m_barFill);
    const QRect border(0, height() - 1, width(), 1);
    if (dirty.intersects(border)) {
        p.fillRect(border, m_barBorder);
    }
}

void TitleBar::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    // Install event filter on the host window once it's known so we can
    // refresh the maximize-button icon when the window state changes.
    if (auto* w = window()) {
        w->installEventFilter(this);
        updateMaximizeIcon();
        updateChromeLayout();
        if (QWindow* handle = w->windowHandle(); handle != m_chromeWindow) {
            if (m_chromeWindow) {
                disconnect(m_chromeWindow, nullptr, this, nullptr);
            }
            m_chromeWindow = handle;
            if (handle) {
                connect(handle, &QWindow::safeAreaMarginsChanged,
                        this, &TitleBar::updateChromeLayout);
            }
        }
        QTimer::singleShot(0, this, &TitleBar::updateChromeLayout);
    }
}

void TitleBar::updateChromeLayout()
{
    if (m_updatingChromeLayout) {
        return;
    }
    const QScopedValueRollback<bool> updating(m_updatingChromeLayout, true);
    QWidget* host = window();
#ifdef Q_OS_MACOS
    mac::updateNativeTitleVisibility(host);
#endif
    const QMargins insets = WindowChrome::contentInsets(host);
    m_captionButtons->setVisible(!WindowChrome::usesNativeCaption(host));
    m_hbox->setContentsMargins(16 + insets.left(), insets.top(),
                               16 + insets.right(), 0);
    setFixedHeight(kHeight + insets.top());
}

void TitleBar::setRadioTabs(const QList<RadioTabEntry>& radios)
{
    if (m_radioTabs) {
        m_radioTabs->setRadios(radios);
    }
    // A new connection finishes discovery without requiring a heartbeat.
    // Repeated snapshots must not cancel a rescan begun while already connected.
    QList<QString> connectedIds;
    for (const RadioTabEntry& radio : radios) {
        if (radio.status == RadioTabStatus::Connected) {
            connectedIds.append(radio.id);
            if (!m_connectedRadioIds.contains(radio.id)) {
                setDiscovering(false);
            }
        }
    }
    m_connectedRadioIds = std::move(connectedIds);
}

void TitleBar::setActiveRadio(const QString& id)
{
    if (m_radioTabs) {
        m_radioTabs->setActiveRadio(id);
    }
}

void TitleBar::setDiscoveredRadios(const QList<RadioTabEntry>& radios)
{
    if (m_radioTabs) {
        m_radioTabs->setDiscoveredRadios(radios);
    }
}

QVariantMap TitleBar::barState() const
{
    QVariantMap audio{
        {QStringLiteral("pcAudioEnabled"), m_pcBtn && m_pcBtn->isChecked()},
        {QStringLiteral("pcAudioLocked"), m_pcBtn && !m_pcBtn->isEnabled()},
        {QStringLiteral("lineoutMuted"), m_speakerBtn && m_speakerBtn->isChecked()},
        {QStringLiteral("headphoneMuted"), m_headphoneBtn && m_headphoneBtn->isChecked()},
        {QStringLiteral("masterVolume"), m_masterSlider ? m_masterSlider->value() : 0},
        {QStringLiteral("headphoneVolume"), m_hpSlider ? m_hpSlider->value() : 0},
        {QStringLiteral("masterText"), m_masterLabel ? m_masterLabel->text() : QString()},
        {QStringLiteral("headphoneText"), m_hpLabel ? m_hpLabel->text() : QString()},
        {QStringLiteral("sliderWidth"), m_masterSlider ? m_masterSlider->width() : 0},
    };

    QVariantMap chrome{
        {QStringLiteral("qtVersion"), QString::fromLatin1(qVersion())},
        {QStringLiteral("nativeCaption"), WindowChrome::usesNativeCaption(window())},
        {QStringLiteral("expandedClientArea"), window()->windowFlags().testFlag(Qt::ExpandedClientAreaHint)},
        {QStringLiteral("frameless"),
         window()->windowFlags().testFlag(Qt::FramelessWindowHint)},
    };
    if (m_captionButtons) {
        chrome.insert(QStringLiteral("captionButtons"), m_captionButtons->state());
    }
#ifdef Q_OS_MACOS
    const QRectF nativeBounds = mac::nativeCaptionBounds(window());
    chrome.insert(QStringLiteral("nativeCaptionRect"),
                  QVariantList{nativeBounds.x(), nativeBounds.y(), nativeBounds.width(), nativeBounds.height()});
#endif

    const QRect screen(mapToGlobal(QPoint(0, 0)), size());
    return QVariantMap{
        {QStringLiteral("height"), height()},
        {QStringLiteral("expectedHeight"), kUnifiedBarHeight},
        {QStringLiteral("screenRect"),
         QVariantList{screen.x(), screen.y(), screen.width(), screen.height()}},
        // Distance from the top of the window to the top of the bar.  Must be
        // 0: anything else means something is reserving a strip above the
        // unified bar, which is exactly the "wasted top row" this design exists
        // to remove.
        {QStringLiteral("offsetInWindow"),
         window() ? mapTo(window(), QPoint(0, 0)).y() : -1},
        {QStringLiteral("minimalMode"), m_minimalMode},
        {QStringLiteral("brand"),
         QVariantMap{
             {QStringLiteral("wordmark"),
              m_brand ? m_brand->wordmarkText() : QString()},
             {QStringLiteral("logoLoaded"), m_brand && m_brand->hasLogo()},
             {QStringLiteral("visible"), m_brand && m_brand->isVisible()},
             {QStringLiteral("rect"), m_brand
                  ? QVariantList{m_brand->x(), m_brand->y(), m_brand->width(), m_brand->height()}
                  : QVariantList{}},
         }},
        {QStringLiteral("update"),
         QVariantMap{
             {QStringLiteral("version"), m_updateVersion},
             {QStringLiteral("visible"), m_updateBadge && m_updateBadge->isVisible()},
         }},
        {QStringLiteral("appMenu"),
         QVariantMap{
             {QStringLiteral("present"), m_appMenuBtn != nullptr},
             {QStringLiteral("visible"), m_appMenuBtn && m_appMenuBtn->isVisible()},
             {QStringLiteral("rect"), m_appMenuBtn
                  ? QVariantList{m_appMenuBtn->x(), m_appMenuBtn->y(),
                                 m_appMenuBtn->width(), m_appMenuBtn->height()}
                  : QVariantList{}},
             {QStringLiteral("menuCount"), m_appMenu ? m_appMenu->actions().size() : 0},
         }},
        {QStringLiteral("radios"), m_radioTabs ? m_radioTabs->state() : QVariantMap{}},
        {QStringLiteral("audio"), audio},
        {QStringLiteral("chrome"), chrome},
        {QStringLiteral("txTimer"), txTimerState()},
    };
}

void TitleBar::markDragHandle(QWidget* widget)
{
    if (!widget) return;
    widget->setProperty(kTitleDragHandleProperty, true);
    widget->setCursor(Qt::OpenHandCursor);
    widget->installEventFilter(this);
}

bool TitleBar::isDragHandle(QObject* obj) const
{
    return obj && obj->property(kTitleDragHandleProperty).toBool();
}

bool TitleBar::isSystemMoveAreaAt(const QPoint& globalPos) const
{
    const QPoint localPos = mapFromGlobal(globalPos);
    if (!rect().contains(localPos)) {
        return false;
    }

    // ANAN-100D port: nothing from the volume-target pill rightwards moves
    // the window, gaps between the controls included.
    if (m_pcBtn && m_pcBtn->isVisible()
        && localPos.x() >= m_pcBtn->mapTo(this, QPoint(0, 0)).x()) {
        return false;
    }

    QWidget* child = childAt(localPos);
    if (!child) {
        return true;
    }

    if (m_menuBar && (child == m_menuBar || m_menuBar->isAncestorOf(child))) {
        const QPoint menuPos = m_menuBar->mapFromGlobal(globalPos);
        return !m_menuBar->actionAt(menuPos);
    }

    for (QWidget* widget = child; widget && widget != this;
         widget = widget->parentWidget()) {
        if (isDragHandle(widget)) {
            return true;
        }
    }

    return false;
}

bool TitleBar::startWindowMove(QMouseEvent* ev)
{
    if (!ev || ev->button() != Qt::LeftButton)
        return false;

    auto* w = window();
    if (!w)
        return false;

    // startSystemMove() reports success on xcb but the WM-driven drag it
    // hands off to is unreliable there (QTBUG-69716) — under Mutter/
    // XWayland (the common case for `QT_QPA_PLATFORM=xcb` on a Wayland
    // desktop) the press is swallowed and the window never follows the
    // pointer (#4827).  Only the Linux frameless fallback reaches this:
    // Cocoa and Windows draw native captions.  Same rule Qt's own
    // QSizeGrip::usePlatformSizeGrip() applies.
    // ANAN fork build 463 (operator, 16.11): "a short click on the title bar
    // leaves the hand cursor everywhere until the next click". On Windows
    // startSystemMove() hands the press to the system move loop, which eats
    // the release of a click that never moved: Qt kept its implicit grab on
    // the title bar, so its open-hand cursor stayed over the whole screen.
    // The press now only arms the move; the system move starts once the
    // pointer has moved past the drag distance (continueWindowMove), and a
    // click alone ends as an ordinary press / release.
    if (!FramelessMoveHelper::systemMoveResizeUnreliable(w) && w->windowHandle()) {
        m_windowMoveActive = true;
        m_windowMoveUsesSystem = true;
        m_windowMoveSystemPending = true;
        m_windowMovePressGlobal = ev->globalPosition().toPoint();
        m_windowMoveStartPos = w->pos();
        grabMouse();   // the moves until then reach us (see below)
        ev->accept();
        return true;
    }

    // Manual-move path: when a child-widget eventFilter consumes the press
    // (returns true), Qt never establishes an implicit grab on the child,
    // so subsequent mouse-move events stop reaching us as soon as the
    // cursor leaves the widget that was clicked.  Explicitly grab on
    // TitleBar so all moves/releases route to our handlers.
    m_windowMoveActive = true;
    m_windowMoveUsesSystem = false;
    m_windowMovePressGlobal = ev->globalPosition().toPoint();
    m_windowMoveStartPos = w->pos();
    grabMouse();

    ev->accept();
    return true;
}

bool TitleBar::continueWindowMove(QMouseEvent* ev)
{
    if (!m_windowMoveActive || !ev)
        return false;

    if (!(ev->buttons() & Qt::LeftButton))
        return finishWindowMove(ev);

    // Build 463: the armed system move, once the pointer really drags.
    if (m_windowMoveSystemPending) {
        const QPoint d = ev->globalPosition().toPoint() - m_windowMovePressGlobal;
        if (d.manhattanLength() >= QApplication::startDragDistance()) {
            m_windowMoveSystemPending = false;
            m_brandPressPending = false;   // build 1084: a drag, not a click
            releaseMouse();
            QWindow* handle = window() ? window()->windowHandle() : nullptr;
            if (handle && handle->startSystemMove()) {
                // The system loop moves the window and ends the press.
                m_windowMoveActive = false;
                m_windowMoveUsesSystem = false;
            } else {
                // Refused: the manual move from here on.
                m_windowMoveUsesSystem = false;
                grabMouse();
            }
        }
        ev->accept();
        return true;
    }

    if (!m_windowMoveUsesSystem) {
        if (auto* w = window()) {
            const QPoint delta = ev->globalPosition().toPoint() - m_windowMovePressGlobal;
            w->move(m_windowMoveStartPos + delta);
        }
    }

    ev->accept();
    return true;
}

bool TitleBar::finishWindowMove(QMouseEvent* ev)
{
    if (!m_windowMoveActive)
        return false;

    const bool wasManual = !m_windowMoveUsesSystem;
    const bool wasPending = m_windowMoveSystemPending;   // build 463: a click, no move
    // Build 1084: a click on the logo / wordmark -- the GitHub page question.
    if (m_brandPressPending) {
        m_brandPressPending = false;
        if (ev && ev->button() == Qt::LeftButton
            && (ev->globalPosition().toPoint() - m_brandPressGlobal).manhattanLength()
                   < QApplication::startDragDistance())
            QTimer::singleShot(0, this, [this]() { showBrandLinkPopup(); });
    }
    m_windowMoveActive = false;
    m_windowMoveUsesSystem = false;
    m_windowMoveSystemPending = false;
    if (wasManual || wasPending)
        releaseMouse();
    if (ev)
        ev->accept();
    return true;
}

// ANAN fork build 1084 (operator, 16.12: "a click on the logo and the word
// Aether opens a small confirmation: open the GitHub page in your browser?
// -- and opens the repository's front page; a click outside closes it with
// no consequences"). Build 1087 (operator): the question alone -- no link,
// no buttons; a click on the small window opens the page. A Qt::Popup: a
// click outside or Esc closes it.
namespace {
class BrandLinkPopup : public QWidget {
public:
    explicit BrandLinkPopup(QWidget* parent)
        : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ev->button() == Qt::LeftButton && rect().contains(ev->position().toPoint())) {
            static const QString kRepoUrl = QStringLiteral("https://github.com/Dfinitski/Ater-ugly_fork");
            qInfo().noquote() << "Title bar: opening" << kRepoUrl << "in the browser";
            QDesktopServices::openUrl(QUrl(kRepoUrl));
            close();
            return;
        }
        QWidget::mousePressEvent(ev);   // outside: Qt closes the popup
    }
};
}  // namespace

void TitleBar::showBrandLinkPopup()
{
    if (m_brandPopup) {
        m_brandPopup->close();
        return;
    }
    auto* popup = new BrandLinkPopup(this);
    popup->setAccessibleName(tr("Open the GitHub page"));
    m_brandPopup = popup;

    auto* outer = new QVBoxLayout(popup);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* panel = new QWidget(popup);
    panel->setObjectName(QStringLiteral("brandLinkPanel"));
    ThemeManager::instance().applyStyleSheet(
        panel,
        QStringLiteral(
            "#brandLinkPanel { background: {{color.background.1}};"
            " border: 1px solid {{color.border.strong}}; border-radius: 8px; }"
            "#brandLinkPanel:hover { border-color: {{color.border.accent}}; }"
            "QLabel { background: transparent; color: {{color.text.primary}}; }"));
    outer->addWidget(panel);
    auto* box = new QVBoxLayout(panel);
    box->setContentsMargins(12, 8, 12, 8);
    box->addWidget(new QLabel(tr("Open the program's page on GitHub in your browser?"), panel));

    popup->adjustSize();
    QPoint at = m_brand ? m_brand->mapToGlobal(QPoint(0, m_brand->height() + 4))
                        : mapToGlobal(QPoint(8, height()));
    if (QScreen* scr = window() && window()->windowHandle() ? window()->windowHandle()->screen() : nullptr) {
        const QRect avail = scr->availableGeometry();
        at.setX(std::clamp(at.x(), avail.left(), std::max(avail.left(), avail.right() - popup->width())));
        at.setY(std::clamp(at.y(), avail.top(), std::max(avail.top(), avail.bottom() - popup->height())));
    }
    popup->move(at);
    popup->show();
}

void TitleBar::handleTitleDoubleClick(QMouseEvent* ev)
{
    if (!ev || ev->button() != Qt::LeftButton)
        return;

    if (m_minimalMode) {
        emit minimalModeWindowedExitRequested();
        ev->accept();
        return;
    }

    if (auto* w = window()) {
        if (w->isMaximized()) w->showNormal();
        else                  w->showMaximized();
        ev->accept();
    }
}

void TitleBar::setAppletPanelControlsVisible(bool visible)
{
    m_panelControlsVisible = visible;   // build 894
    if (m_dockLeftLbl)  m_dockLeftLbl->setVisible(visible);
    if (m_dockRightLbl) m_dockRightLbl->setVisible(visible);
    if (m_dockBothLbl)  m_dockBothLbl->setVisible(visible && m_dualAllowed);
    // Build 1047: the pop-out stays in two-panel mode too -- clicking it
    // leaves two-panel mode and floats the panel.
    if (m_popOutLbl)    m_popOutLbl->setVisible(visible);
    // The trio is BRACKETED by separators; with the icons gone the two
    // dividers sit adjacent and one dangles (8600 field report).  The
    // trailing one belongs to the cluster and hides with it.
    if (m_dockSep)      m_dockSep->setVisible(visible);
}

#ifdef Q_OS_WIN
// Build 1051: the one user32 call the dead-window check needs (see
// reviveDeadTopLevelWindows), declared like GetAsyncKeyState below.
extern "C" __declspec(dllimport) int __stdcall IsWindow(void* hWnd);
#endif

// Build 1051 (operator's log 13.12, build 1048: after AetherMap the menu
// button opens nothing). Opening AetherMap made Qt re-create the main
// window's native window (the spectrum's QRhi released and initialized again
// at the same moment). Windows destroys every window OWNED by the old one
// with it -- the app menu, shown before as an owned tool / popup window
// ("External WM_DESTROY received for ... titleBarAppMenuWindow"). Qt keeps
// the QWindow with no native window behind it, so every later show of that
// menu is invisible ("exposed false, geometry 0x0") until a restart.
// A hidden top-level whose native window is gone has its QWindow destroyed
// here, so the next show creates a fresh one. Returns how many.
static int reviveDeadTopLevelWindows()
{
    int revived = 0;
#ifdef Q_OS_WIN
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* w : tops) {
        QWindow* handle = w ? w->windowHandle() : nullptr;
        if (!handle || !handle->handle())
            continue;   // never created: nothing to revive
        const WId id = handle->winId();
        if (id != 0 && IsWindow(reinterpret_cast<void*>(id)))
            continue;   // alive
        const QString name = QStringLiteral("%1 \"%2\"")
            .arg(QString::fromLatin1(w->metaObject()->className()), w->objectName());
        if (w->isVisible()) {
            qCWarning(lcGui).noquote() << "TitleBar: visible window" << name
                                       << "has lost its native window (left as it is)";
            continue;
        }
        qCWarning(lcGui).noquote() << "TitleBar: native window of" << name
                                   << "was destroyed with its owner -- made afresh on the next show";
        handle->destroy();
        ++revived;
    }
#endif
    return revived;
}

#ifdef Q_OS_WIN
// Build 1051: defined after StickyMenuTree (below), which it closes.
static void afterMainWindowRecreated(QObject* stickyTree, QWidget* mainWindow);
#endif

bool TitleBar::eventFilter(QObject* obj, QEvent* ev)
{
#ifdef Q_OS_WIN
    // Build 1051: the main window's native window was re-created (see
    // reviveDeadTopLevelWindows). After the event: the owned windows are gone
    // by then. A sticky tree open across it is closed first.
    if (obj == window() && ev->type() == QEvent::WinIdChange) {
        QTimer::singleShot(0, this, [this]() { afterMainWindowRecreated(m_stickyAppMenu, window()); });
    }
#endif
    if (obj == window() && ev->type() == QEvent::WindowStateChange) {
        updateMaximizeIcon();
        updateChromeLayout();
        return QWidget::eventFilter(obj, ev);
    }

    if (m_windowMoveActive) {
        if (ev->type() == QEvent::MouseMove)
            return continueWindowMove(static_cast<QMouseEvent*>(ev));
        if (ev->type() == QEvent::MouseButtonRelease)
            return finishWindowMove(static_cast<QMouseEvent*>(ev));
    }

    if (obj == m_menuBar && m_appMenu) {
        // Keep the hamburger in step with menus added to the bar later.
        if (ev->type() == QEvent::ActionAdded) {
            auto* ae = static_cast<QActionEvent*>(ev);
            QAction* before = ae->before();
            m_appMenu->insertAction(m_appMenu->actions().contains(before) ? before : nullptr,
                                    ae->action());
            roundMenuTree(ae->action()->menu());
            addAppMenuMnemonic(ae->action());
        } else if (ev->type() == QEvent::ActionRemoved) {
            auto* ae = static_cast<QActionEvent*>(ev);
            m_appMenu->removeAction(ae->action());
            removeAppMenuMnemonic(ae->action());
        }
    }

    if (obj == m_menuBar) {
        if (ev->type() == QEvent::MouseButtonDblClick) {
            auto* me = static_cast<QMouseEvent*>(ev);
            if (me->button() == Qt::LeftButton && !m_menuBar->actionAt(me->pos())) {
                handleTitleDoubleClick(me);
                return me->isAccepted();
            }
        } else if (ev->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(ev);
            if (me->button() == Qt::LeftButton && !m_menuBar->actionAt(me->pos()))
                return startWindowMove(me);
        }
    }

    if (ev->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(ev);
        if (me->button() == Qt::LeftButton) {
            if (obj == m_dockLeftLbl) {
                emit dockAppletLeftRequested();
                return true;
            }
            if (obj == m_dockRightLbl) {
                emit dockAppletRightRequested();
                return true;
            }
            if (obj == m_dockBothLbl) {
                emit dockAppletBothRequested();   // build 894
                return true;
            }
            if (obj == m_popOutLbl) {
                emit popOutAppletRequested();
                return true;
            }
        }
    }
    return QWidget::eventFilter(obj, ev);
}

void TitleBar::setAppletFloating(bool floating)
{
    m_appletPanelFloating = floating;
    if (m_popOutLbl)
        m_popOutLbl->setPixmap(buildPopOutIcon(m_popOutLbl, floating));
}

void TitleBar::setAppletDockState(bool visible, bool left)
{
    m_appletPanelVisible = visible;
    m_appletPanelDockedLeft = left;
    // Build 894: in two-panel mode the both-sides icon is the lit one.
    const bool dual = m_dualAllowed && m_dualActive;
    if (m_dockLeftLbl)
        m_dockLeftLbl->setPixmap(
            buildDockSideIcon(m_dockLeftLbl, true, visible && left && !dual));
    if (m_dockRightLbl)
        m_dockRightLbl->setPixmap(
            buildDockSideIcon(m_dockRightLbl, false, visible && !left && !dual));
    if (m_dockBothLbl)
        m_dockBothLbl->setPixmap(buildDockBothIcon(m_dockBothLbl, visible && dual));
}

void TitleBar::setAppletDualState(bool allowed, bool active)
{
    m_dualAllowed = allowed;
    m_dualActive = active;
    if (m_dockBothLbl)
        m_dockBothLbl->setVisible(m_panelControlsVisible && allowed);
    // Build 1047: the pop-out stays in two-panel mode; clicking it leaves
    // two-panel mode and floats the panel at its last float geometry.
    if (m_popOutLbl)
        m_popOutLbl->setVisible(m_panelControlsVisible);
    setAppletDockState(m_appletPanelVisible, m_appletPanelDockedLeft);
}

void TitleBar::updateMaximizeIcon()
{
    if (!m_captionButtons) {
        return;
    }
    auto* w = window();
    // In minimal mode the control leaves minimal mode rather than restoring, so
    // it keeps the un-maximized square regardless of the real window state.
    m_captionButtons->setMaximized(!m_minimalMode && w && w->isMaximized());
}

void TitleBar::mousePressEvent(QMouseEvent* ev)
{
    // Build 1084: a press on the logo / wordmark (it ignores presses, so they
    // come up here) -- a click if released without a drag (finishWindowMove).
    m_brandPressPending = ev->button() == Qt::LeftButton && m_brand && m_brand->isVisible()
        && m_brand->geometry().contains(ev->position().toPoint());
    m_brandPressGlobal = ev->globalPosition().toPoint();
    // Bare title-bar gaps arrive here; non-interactive child widgets are
    // tagged in markDragHandle() and routed through eventFilter().
    // ANAN-100D port: not right of the volume-target pill (see
    // isSystemMoveAreaAt()).
    const bool rightOfAudio = m_pcBtn && m_pcBtn->isVisible()
        && ev->position().toPoint().x() >= m_pcBtn->mapTo(this, QPoint(0, 0)).x();
    if (!rightOfAudio && startWindowMove(ev))
        return;
    QWidget::mousePressEvent(ev);
}

void TitleBar::mouseMoveEvent(QMouseEvent* ev)
{
    if (continueWindowMove(ev))
        return;
    QWidget::mouseMoveEvent(ev);
}

void TitleBar::mouseReleaseEvent(QMouseEvent* ev)
{
    if (finishWindowMove(ev))
        return;
    QWidget::mouseReleaseEvent(ev);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent* ev)
{
    // Standard Linux/Windows convention: double-click the title bar to
    // toggle maximize.  Same child-passthrough rule as mousePressEvent.
    handleTitleDoubleClick(ev);
    if (ev->isAccepted())
        return;
    QWidget::mouseDoubleClickEvent(ev);
}

#ifdef Q_OS_WIN
// Build 520: the one user32 call StickyMenuTree needs, declared here rather
// than through <windows.h> (its min/max/near/far macros).
extern "C" __declspec(dllimport) short __stdcall GetAsyncKeyState(int vKey);
#endif

// ANAN fork build 516 (operator, 19.11: "the settings menu tree is deeply
// nested, and a click on any option closes it. Keep it open until a click
// outside the options or a second click on the button that opens it. Windows
// opened from the menu do not count, and clicks in them must not close the
// tree").
//
// A QMenu is a popup: it holds the mouse, so nothing else can be clicked
// while it is up, and Qt closes it on any press outside. While the tree is
// open from the hamburger, its menus are therefore shown as frameless tool
// windows instead (same widgets, same look, submenus opening on hover as
// before), and this object, as an application event filter:
//  - takes the release on an item: the action is triggered and the tree
//    stays (QMenu would hide every level);
//  - closes the tree on a press in the main window (anywhere but the tree);
//    a press in any other window -- one opened from the menu -- is left alone;
//  - closes it when the main window moves, resizes, minimises or hides.
// When the tree closes the menus get their popup flags back, so the menu
// bar, Alt+letter and context uses of the same menus are as before.
// Windows only: a tool window cannot place itself on Wayland, and macOS has
// its native menu bar.
class StickyMenuTree final : public QObject {
public:
    StickyMenuTree(QMenu* root, QWidget* bar)
        : QObject(bar), m_root(root), m_bar(bar)
    {
        connect(m_root, &QMenu::aboutToHide, this, [this] {
            // Hidden by Qt itself (an item activated from the keyboard, Esc).
            QTimer::singleShot(0, this, [this] {
                if (m_open && !m_root->isVisible())
                    finish();
            });
        });
    }
    [[nodiscard]] bool isOpen() const { return m_open; }
    void open(const QPoint& globalPos)
    {
        if (m_open)
            return;
        m_open = true;
        m_eatRelease = false;
        prepare(m_root);
        qApp->installEventFilter(this);
        m_root->popup(globalPos);
    }
    void close()
    {
        if (!m_open)
            return;
        m_root->hide();   // its hideEvent hides the open submenus
        finish();
    }

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override
    {
        if (!m_open) {
            // Build 519: the release of the press that closed the tree.
            if (m_eatRelease) {
                const QEvent::Type t = ev->type();
                if (t == QEvent::MouseButtonRelease || t == QEvent::MouseButtonPress
                    || t == QEvent::MouseButtonDblClick) {
                    m_eatRelease = false;
                    qApp->removeEventFilter(this);
                    return t == QEvent::MouseButtonRelease;
                }
            }
            return false;
        }
        auto* w = qobject_cast<QWidget*>(obj);
        if (!w)
            return false;
        switch (ev->type()) {
        case QEvent::MouseButtonRelease: {
            auto* menu = qobject_cast<QMenu*>(w);
            if (!menu || !m_menus.contains(menu))
                return false;
            auto* me = static_cast<QMouseEvent*>(ev);
            QAction* a = menu->actionAt(me->position().toPoint());
            if (a && qobject_cast<QWidgetAction*>(a))
                return false;   // a control embedded in the menu: its own
            if (a && me->button() == Qt::LeftButton && !a->menu() && !a->isSeparator()
                && a->isEnabled()) {
                // Outside this handler: an action may open a modal window.
                QTimer::singleShot(0, a, [a] { a->trigger(); });
            }
            return true;   // never QMenu's own release: it hides the tree
        }
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
            // Build 519 (operator, 19.11): the first click outside only closes
            // the tree -- it does nothing else, as with the panadapter's side
            // menus. The press is taken here, and its release after it.
            if (!inTree(w) && w->window() == m_bar->window()) {
                m_eatRelease = true;
                close();
                return true;
            }
            return false;
        case QEvent::NonClientAreaMouseButtonPress:
            if (!inTree(w) && w->window() == m_bar->window())
                close();
            return false;
        case QEvent::Move:
        case QEvent::Resize:
            // Build 520 (operator, 19.11): also when the operator drags or
            // resizes another window of the application -- one opened from
            // the menu included -- the tree would stay hanging over it. Told
            // from a window that is only being shown and placed by the mouse
            // button, which is down during a drag.
            if (w == m_bar->window() || (userDragsWindow(w) && !inTree(w)))
                close();
            return false;
        case QEvent::WindowStateChange:
        case QEvent::Hide:
        case QEvent::Close:
            if (w == m_bar->window())
                close();
            return false;
        default:
            return false;
        }
    }

private:
    // A top-level window (not a popup or a tooltip) moved or resized while
    // the left mouse button is physically down: the operator is dragging it.
    [[nodiscard]] static bool userDragsWindow(const QWidget* w)
    {
#ifdef Q_OS_WIN
        if (!w->isWindow())
            return false;
        const Qt::WindowType t = w->windowType();
        if (t != Qt::Window && t != Qt::Dialog && t != Qt::Tool)
            return false;
        // VK_LBUTTON is the physical left button (1), VK_RBUTTON (2) with
        // the buttons swapped; either held means a drag here.
        return GetAsyncKeyState(1) < 0 || GetAsyncKeyState(2) < 0;
#else
        Q_UNUSED(w);
        return false;
#endif
    }
    [[nodiscard]] bool inTree(const QWidget* w) const
    {
        for (QMenu* m : m_menus) {
            if (w == m || m->isAncestorOf(w))
                return true;
        }
        return false;
    }
    void prepare(QMenu* menu)
    {
        if (!menu || m_menus.contains(menu))
            return;
        m_menus.insert(menu);
        if (!menu->property("aetherStickyHooked").toBool()) {
            menu->setProperty("aetherStickyHooked", true);
            connect(menu, &QObject::destroyed, this, [this, menu] {
                m_menus.remove(menu);
                m_flags.remove(menu);
            });
            // Connected last, so it runs after the menu's own aboutToShow
            // slots: submenus they have just built are taken in too.
            connect(menu, &QMenu::aboutToShow, this, [this, menu] {
                if (!m_open || !m_menus.contains(menu))
                    return;
                const auto actions = menu->actions();
                for (QAction* a : actions)
                    prepare(a->menu());
            });
        }
        const Qt::WindowFlags was = menu->windowFlags();
        m_flags.insert(menu, was);
        Qt::WindowFlags f = was & ~Qt::WindowType_Mask;
        f |= Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus;
        menu->setWindowFlags(f);
        menu->setAttribute(Qt::WA_ShowWithoutActivating, true);
        const auto actions = menu->actions();
        for (QAction* a : actions)
            prepare(a->menu());
    }
    void finish()
    {
        m_open = false;
        if (!m_eatRelease)   // build 519: kept until that release has come
            qApp->removeEventFilter(this);
        const QSet<QMenu*> menus = m_menus;
        m_menus.clear();
        for (QMenu* menu : menus) {
            menu->hide();
            menu->setAttribute(Qt::WA_ShowWithoutActivating, false);
            menu->setWindowFlags(m_flags.value(menu, (menu->windowFlags() & ~Qt::WindowType_Mask) | Qt::Popup));
        }
        m_flags.clear();
    }

    QMenu* m_root;
    QWidget* m_bar;
    bool m_open = false;
    bool m_eatRelease = false;   // build 519
    QSet<QMenu*> m_menus;
    QHash<QMenu*, Qt::WindowFlags> m_flags;
};

#ifdef Q_OS_WIN
// Build 1051: see the WinIdChange branch of TitleBar::eventFilter().
static void afterMainWindowRecreated(QObject* stickyTree, QWidget* mainWindow)
{
    // Build 1052: which kind of native surface the main window has now. Also
    // logged at its first creation; a second line in a session is a
    // re-creation (and its surface type says why).
    if (QWindow* handle = mainWindow ? mainWindow->windowHandle() : nullptr) {
        const char* kind = "other";
        switch (handle->surfaceType()) {
        case QSurface::RasterSurface:    kind = "raster"; break;
        case QSurface::OpenGLSurface:    kind = "OpenGL"; break;
        case QSurface::Direct3DSurface:  kind = "Direct3D"; break;
        case QSurface::VulkanSurface:    kind = "Vulkan"; break;
        default: break;
        }
        qCWarning(lcGui) << "TitleBar: main window native window created, surface" << kind;
    }
    auto* tree = static_cast<StickyMenuTree*>(stickyTree);
    if (tree && tree->isOpen())
        tree->close();
    const int revived = reviveDeadTopLevelWindows();
    if (revived > 0)
        qCWarning(lcGui) << "TitleBar: main window re-created --" << revived
                         << "owned window(s) made ready again";
}
#endif

// Build 1048: one line naming a widget for the app-menu diagnostics.
static QString describeMenuWidget(const QWidget* w)
{
    if (!w)
        return QStringLiteral("none");
    return QStringLiteral("%1 \"%2\"%3")
        .arg(QString::fromLatin1(w->metaObject()->className()),
             w->objectName(),
             w->isVisible() ? QString() : QStringLiteral(" (hidden)"));
}

void TitleBar::setMenuBar(QMenuBar* mb)
{
    if (!mb) return;
    AetherSDR::ThemeManager::instance().applyStyleSheet(mb, "QMenuBar { background: transparent; color: {{color.text.secondary}}; font-size: 12px; }"
        "QMenuBar::item { padding: 4px 8px; }"
        "QMenuBar::item:selected { background: {{color.background.1}}; color: {{color.text.primary}}; }"
        "QMenu { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; }"
        "QMenu::item:selected { background: {{color.background.2}}; }"
        "QMenu::separator { height: 1px; background: {{color.background.2}}; margin: 4px 8px; }");
    mb->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    m_menuBar = mb;
    m_menuBar->installEventFilter(this);
    // Reparent into the bar either way, so QMainWindow no longer lays it out
    // above the central widget.
    m_hbox->insertWidget(m_menuBarSlot, mb);
    if (mb->isNativeMenuBar())
        return;   // macOS / a global-menu desktop shows the menus itself

    // An inline menu bar does not sit on the 52 px bar's centre line, so
    // its menus move into a hamburger ahead of the brand.  The bar stays
    // hidden but alive: the automation bridge resolves menu actions through
    // it, and MainWindow keeps building menus into it.
    mb->hide();

    // Rounded, slightly see-through panels (RoundedMenu.h).
    AetherSDR::ThemeManager::instance().applyStyleSheet(mb,
        QStringLiteral("QMenuBar { background: transparent; }") + kRoundedMenuRules);

    m_appMenu = new QMenu(this);
    m_appMenu->setObjectName(QStringLiteral("titleBarAppMenu"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_appMenu, kRoundedMenuRules);
    m_appMenu->addActions(mb->actions());
    roundMenuTree(m_appMenu);
    for (QAction* a : mb->actions())
        addAppMenuMnemonic(a);

    m_appMenuBtn = new QPushButton(this);
    m_appMenuBtn->setObjectName(QStringLiteral("titleBarAppMenuButton"));
    m_appMenuBtn->setFlat(true);
    m_appMenuBtn->setFixedSize(32, 32);
    m_appMenuBtn->setIconSize(QSize(18, 18));
    m_appMenuBtn->setIcon(buildAppMenuIcon(m_appMenuBtn));
    m_appMenuBtn->setCursor(Qt::PointingHandCursor);
    m_appMenuBtn->setToolTip(tr("Open menu"));
    m_appMenuBtn->setAccessibleName(tr("Application menu"));
    // popup(), not a button-owned menu: QToolButton/QPushButton open those
    // with exec(), whose nested event loop re-enters discovery, socket and
    // timer callbacks for as long as a menu is open.  Opened on press, like a
    // menu bar; the press that dismissed the menu is replayed to this button
    // straight away, and must not reopen it.
    connect(m_appMenu, &QMenu::aboutToHide, this, [this]() { m_appMenuClosed.start(); });
#ifdef Q_OS_WIN
    m_stickyAppMenu = new StickyMenuTree(m_appMenu, this);   // build 516
#endif
    connect(m_appMenuBtn, &QPushButton::pressed, this, [this]() {
        // Also the second press on the button while the tree is open: the
        // press closed it a moment ago (StickyMenuTree), and must not reopen it.
        if (m_appMenuClosed.isValid() && m_appMenuClosed.elapsed() < 100)
            return;
        const QPoint at = m_appMenuBtn->mapToGlobal(QPoint(0, m_appMenuBtn->height()));
        if (auto* sticky = static_cast<StickyMenuTree*>(m_stickyAppMenu)) {
            // Build 1048 (field report: after AetherMap the menu button does
            // nothing until a restart). The state at the press goes to the log
            // (warning level: aether.gui logs warnings only by default).
            qCWarning(lcGui).noquote()
                << "TitleBar: app menu press -- tree open" << sticky->isOpen()
                << "| menu visible" << m_appMenu->isVisible()
                << "| mouse grabber" << describeMenuWidget(QWidget::mouseGrabber())
                << "| popup" << describeMenuWidget(QApplication::activePopupWidget())
                << "| active window" << describeMenuWidget(QApplication::activeWindow());
            // Build 1051: backstop for the WinIdChange path in eventFilter() --
            // a menu window destroyed with its owner is made ready again.
            if (!sticky->isOpen())
                (void)reviveDeadTopLevelWindows();
            // A tree that counts as open with no menu on screen: this press
            // would only "close" it. Reset it and open the menu now.
            if (sticky->isOpen() && !m_appMenu->isVisible()) {
                qCWarning(lcGui) << "TitleBar: app menu tree was open with no menu on screen -- reset";
                sticky->close();
            }
            if (sticky->isOpen()) {
                sticky->close();
                return;
            }
            sticky->open(at);
            // The tree is shown as tool windows. If the menu did not come up
            // on screen, fall back to the plain popup menu, so the button
            // never stays dead.
            QTimer::singleShot(250, this, [this, at]() {
                auto* tree = static_cast<StickyMenuTree*>(m_stickyAppMenu);
                if (!tree || !tree->isOpen() || !m_appMenu)
                    return;
                QWindow* handle = m_appMenu->windowHandle();
                const bool shown = m_appMenu->isVisible() && handle && handle->isExposed();
                if (shown)
                    return;
                qCWarning(lcGui).noquote()
                    << "TitleBar: app menu tree not on screen after opening -- visible"
                    << m_appMenu->isVisible() << "| exposed" << (handle && handle->isExposed())
                    << "| geometry" << m_appMenu->geometry()
                    << "| transient parent"
                    << ((handle && handle->transientParent())
                            ? handle->transientParent()->title() : QStringLiteral("none"))
                    << "-- plain popup instead";
                tree->close();
                m_appMenu->popup(at);
            });
            return;
        }
        m_appMenu->popup(at);
    });
    // Menu shortcuts keep firing with the bar hidden because this visible
    // button carries the menu's action, which passes Qt's shortcut-context
    // check.  Hiding the button as well would silence them.
    m_appMenuBtn->addAction(m_appMenu->menuAction());
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_appMenuBtn, QStringLiteral(
        "QPushButton { border: none; border-radius: 4px; background: transparent; }"
        "QPushButton:hover, QPushButton:pressed { background: {{color.titlebar.caption.hover}}; }"));
    m_hbox->insertWidget(0, m_appMenuBtn);
    if (m_minimalMode)
        m_appMenuBtn->hide();
}

void TitleBar::addAppMenuMnemonic(QAction* menuAction)
{
    if (!menuAction || !menuAction->menu() || m_appMenuMnemonics.contains(menuAction))
        return;
    const QKeySequence key = QKeySequence::mnemonic(menuAction->text());
    if (key.isEmpty())
        return;
    auto* shortcut = new QShortcut(key, this);
    connect(shortcut, &QShortcut::activated, this, [this, menuAction]() {
        // Same reach as the bar's own mnemonics: none in minimal mode, none
        // for a menu the radio's capabilities have hidden.
        if (!m_appMenuBtn || !m_appMenuBtn->isVisible() || !menuAction->isVisible()
            || !menuAction->isEnabled())
            return;
        if (QMenu* menu = menuAction->menu())
            menu->popup(m_appMenuBtn->mapToGlobal(QPoint(0, m_appMenuBtn->height())));
    });
    m_appMenuMnemonics.insert(menuAction, shortcut);
}

void TitleBar::removeAppMenuMnemonic(QAction* menuAction)
{
    delete m_appMenuMnemonics.take(menuAction);
}

void TitleBar::setPcAudioLocked(bool locked)
{
    // ANAN-100D port: the pill is the volume-target selector now and is never
    // disabled; PC audio itself stays on.
    Q_UNUSED(locked);
}

void TitleBar::setPcAudioEnabled(bool on)
{
    Q_UNUSED(on);
}

void TitleBar::setCodecVolume(int pct)
{
    m_codecVolume = std::clamp(pct, 0, 100);
    auto& ss = AppSettings::instance();
    ss.setValue("CodecVolume", m_codecVolume);
    ss.save();
    if (m_codecTarget && m_masterSlider) {
        QSignalBlocker b(m_masterSlider);
        m_masterSlider->setValue(m_codecVolume);
        if (m_masterLabel)
            m_masterLabel->setText(QString::number(m_codecVolume));
    }
    emit codecVolumeChanged(m_codecVolume);
}

void TitleBar::applyVolumeTarget()
{
    if (!m_pcBtn || !m_masterSlider || !m_speakerBtn)
        return;
    m_pcBtn->setText(m_codecTarget ? QStringLiteral("Codec") : QStringLiteral("PC Audio"));
    {
        QSignalBlocker bs(m_masterSlider);
        m_masterSlider->setValue(m_codecTarget ? m_codecVolume : m_pcVolume);
    }
    m_masterLabel->setText(QString::number(m_masterSlider->value()));
    {
        QSignalBlocker bm(m_speakerBtn);
        m_speakerBtn->setChecked(m_codecTarget ? m_codecMuted : m_pcMuted);
    }
    applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, m_speakerBtn->isChecked());
    m_masterSlider->setAccessibleName(m_codecTarget ? QStringLiteral("Codec volume")
                                                    : QStringLiteral("Master volume"));
    m_speakerBtn->setToolTip(m_codecTarget ? QStringLiteral("Click to mute/unmute the radio's codec")
                                           : QStringLiteral("Click to mute/unmute line out"));
    applyPcAudioStyle();
    updatePcAudioToolTip();
}

void TitleBar::applyPcAudioStyle()
{
    if (!m_pcBtn) {
        return;
    }
    // Build 251: the pill paints itself (PillButton); the same colours as the
    // stylesheet it replaced.
    auto* pill = static_cast<PillButton*>(m_pcBtn);
    if (m_codecTarget)
        pill->setPillColors(QStringLiteral("color.border.accent"), QStringLiteral("color.text.primary"));
    else if (m_pcBtn->isChecked())
        pill->setPillColors(QStringLiteral("color.accent.success"), QStringLiteral("color.text.primary"));
    else
        pill->setPillColors(QStringLiteral("color.border.strong"), QStringLiteral("color.text.secondary"));
}

void TitleBar::setPcAudioDevices(const QString& inputDevice, const QString& outputDevice)
{
    m_pcAudioInputDevice = inputDevice.trimmed();
    m_pcAudioOutputDevice = outputDevice.trimmed();
    updatePcAudioToolTip();
}

void TitleBar::updatePcAudioToolTip()
{
    if (!m_pcBtn)
        return;

    const QString input = m_pcAudioInputDevice.isEmpty()
        ? tr("Unavailable")
        : m_pcAudioInputDevice;
    const QString output = m_pcAudioOutputDevice.isEmpty()
        ? tr("Unavailable")
        : m_pcAudioOutputDevice;

    m_pcBtn->setToolTip(
        (m_codecTarget
             ? tr("Volume control: the radio's codec (speaker / headphone jacks).\n"
                  "Click to control the computer's audio instead.")
             : tr("Volume control: this computer's audio output.\n"
                  "Click to control the radio's codec instead."))
        + tr("\nInput: %1\nOutput: %2").arg(input, output));
}

void TitleBar::setLineoutMuted(bool muted)
{
    m_pcMuted = muted;
    if (m_codecTarget)
        return;   // the icon shows the codec's mute; the PC's is kept
    QSignalBlocker b(m_speakerBtn);
    m_speakerBtn->setChecked(muted);
    applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, muted);
}

// ANAN fork build 1225: the PC's and the codec's mute together (MIDI "Mute").
void TitleBar::setAllMuted(bool muted)
{
    if (m_pcMuted != muted) {
        m_pcMuted = muted;
        emit lineoutMuteChanged(muted);
    }
    if (m_codecMuted != muted) {
        m_codecMuted = muted;
        auto& ss = AppSettings::instance();
        ss.setValue("CodecMuted", muted ? "True" : "False");
        ss.save();
        emit codecMuteChanged(muted);
    }
    if (m_speakerBtn) {
        QSignalBlocker b(m_speakerBtn);
        m_speakerBtn->setChecked(m_codecTarget ? m_codecMuted : m_pcMuted);
        applyAudioIcon(m_speakerBtn, AudioIcon::Speaker, m_speakerBtn->isChecked());
    }
}

void TitleBar::setHeadphoneMuted(bool muted)
{
    QSignalBlocker b(m_headphoneBtn);
    m_headphoneBtn->setChecked(muted);
    // Explicit, not redundant (#4722): the blocker above suppresses `toggled`,
    // which is what normally swaps the mark, so without this the button's
    // checked state and its mark disagree. Was a setText() of a 🔇/🎧 emoji
    // before the bar's marks became painter-drawn icons; the contract is
    // unchanged, only what carries it.
    applyAudioIcon(m_headphoneBtn, AudioIcon::Headphone, muted);
}

void TitleBar::setMasterVolume(int pct)
{
    m_pcVolume = pct;
    if (m_codecTarget)
        return;   // the slider shows the codec's level; the PC's is kept
    QSignalBlocker b(m_masterSlider);
    m_masterSlider->setValue(pct);
    m_masterLabel->setText(QString::number(pct));
}

void TitleBar::setHeadphoneVolume(int pct)
{
    QSignalBlocker b(m_hpSlider);
    m_hpSlider->setValue(pct);
    m_hpLabel->setText(QString::number(pct));
}

void TitleBar::setHeadphoneAvailable(bool available)
{
    if (available == m_headphoneAvailable)
        return;
    m_headphoneAvailable = available;
    // Value and checked state are deliberately left alone, both ways: the
    // pair reports no level while unavailable, and the edge that changes its
    // availability (connect, disconnect) is not a level the radio reported.
    m_headphoneBtn->setEnabled(available);
    m_hpSlider->setEnabled(available);
    m_hpLabel->setEnabled(available);
    if (available) {
        // The constructor's wording, verbatim.
        m_headphoneBtn->setToolTip(QStringLiteral("Click to mute/unmute headphones"));
        m_headphoneBtn->setAccessibleDescription(
            QStringLiteral("Mute or unmute headphone audio"));
        m_hpSlider->setToolTip(QString());
        m_hpSlider->setAccessibleDescription(
            QStringLiteral("Headphone volume level, 0 to 100 percent"));
        return;
    }
    const QString muteReason = QString::fromLatin1(kHeadphoneMuteUnavailableReason);
    const QString volumeReason = QString::fromLatin1(kHeadphoneLevelUnavailableReason);
    m_headphoneBtn->setToolTip(muteReason);
    m_headphoneBtn->setAccessibleDescription(muteReason);
    m_hpSlider->setToolTip(volumeReason);
    m_hpSlider->setAccessibleDescription(volumeReason);
}

void TitleBar::setMultiFlexStatus(int count, const QStringList& names)
{
    if (count > 0) {
        m_mfBtn->setVisible(true);
        QString tip = QString("multiFLEX — %1 other client%2:\n")
            .arg(count).arg(count > 1 ? "s" : "");
        for (const QString& n : names)
            tip += "  " + n + "\n";
        m_mfBtn->setToolTip(tip.trimmed());
    } else {
        m_mfBtn->setVisible(false);
    }
}

void TitleBar::setOtherClientTx(bool transmitting, const QString& station)
{
    if (transmitting && !station.isEmpty()) {
        m_otherTxLabel->setText(QString("TX %1").arg(station));
        m_otherTxLabel->setVisible(true);
    } else {
        m_otherTxLabel->setVisible(false);
    }
}

void TitleBar::setExperimentalRadioFamily(const QString& familyName)
{
    if (!m_experimentalRadioLabel) {
        return;
    }

    const QString trimmed = familyName.trimmed();
    const bool experimental = !trimmed.isEmpty();
    m_experimentalRadioLabel->setToolTip(
        experimental
            ? QStringLiteral("%1 radio support is experimental").arg(trimmed)
            : QString());
    m_experimentalRadioLabel->setAccessibleDescription(
        experimental
            ? QStringLiteral("Connected to %1; some controls, meters, and features may be "
                             "incomplete")
                  .arg(trimmed)
            : QString());
    m_experimentalRadioLabel->setVisible(experimental);
}

void TitleBar::setUpdateAvailable(const QString& latestVersion)
{
    // The release tag is network text, so only the parsed digits reach the
    // tooltip (which Qt may render as rich text).
    const VersionNumber parsed = VersionNumber::parse(latestVersion);
    m_updateVersion = parsed.isNull() ? QString() : parsed.toString();
    if (m_updateBadge) {
        const QString tip = m_updateVersion.isEmpty()
            ? QString()
            : QStringLiteral("AetherSDR v%1 is available. Click for details.")
                  .arg(m_updateVersion);
        m_updateBadge->setToolTip(tip);
        m_updateBadge->setAccessibleDescription(tip);
    }
    refreshUpdateBadge();
}

void TitleBar::refreshUpdateBadge()
{
    if (m_updateBadge) {
        m_updateBadge->setVisible(!m_updateVersion.isEmpty() && !m_minimalMode);
    }
}

QString TitleBar::formatTxElapsed(qint64 ms) const
{
    const qint64 totalSec = ms / 1000;
    const qint64 h = totalSec / 3600;
    const qint64 m = (totalSec % 3600) / 60;
    const qint64 s = totalSec % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

void TitleBar::updateTxTimerText()
{
    const qint64 ms = m_txTimerRunning ? m_txElapsed.elapsed() : m_txFrozenMs;
    m_txTimerLabel->setText(formatTxElapsed(ms));
}

void TitleBar::setOperatorTransmitting(bool active)
{
    if (active) {
        if (m_txTimerRunning)
            return;   // duplicate rising edge — keep the in-progress timer
                      // running rather than resetting the elapsed clock to 0.
                      // A genuine new over is always preceded by an unkey
                      // (falling edge) that clears m_txTimerRunning first.
        // Key-up: cancel any pending hold/fade, restart from 0:00 (each
        // transmission is its own timer), and show at full opacity.
        m_txTimerHoldTimer->stop();
        m_txTimerFade->stop();
        m_txTimerOpacity->setOpacity(1.0);
        m_txTimerRunning = true;
        m_txFrozenMs = 0;
        m_txElapsed.restart();
        updateTxTimerText();
        m_txTimerLabel->setVisible(true);
        m_txTimerTick->start();
        return;
    }

    if (!m_txTimerRunning)
        return;   // spurious/duplicate unkey — nothing to freeze

    // Unkey: freeze the final elapsed time, stop ticking, and hold the reading
    // on-screen for 15s before fading out.
    m_txFrozenMs = m_txElapsed.elapsed();
    m_txTimerRunning = false;
    m_txTimerTick->stop();
    updateTxTimerText();
    m_txTimerOpacity->setOpacity(1.0);
    m_txTimerLabel->setVisible(true);
    m_txTimerHoldTimer->start();
}

QVariantMap TitleBar::txTimerState() const
{
    const qint64 ms = m_txTimerRunning ? m_txElapsed.elapsed() : m_txFrozenMs;
    return QVariantMap{
        {QStringLiteral("visible"), m_txTimerLabel && m_txTimerLabel->isVisible()},
        {QStringLiteral("running"), m_txTimerRunning},
        {QStringLiteral("holding"), m_txTimerHoldTimer && m_txTimerHoldTimer->isActive()},
        {QStringLiteral("fading"),
            m_txTimerFade && m_txTimerFade->state() == QAbstractAnimation::Running},
        {QStringLiteral("elapsedMs"), ms},
        // Derive text from the same live `ms` as elapsedMs so the two never
        // disagree (the label itself is only repainted at 5 Hz). (#4131 review)
        {QStringLiteral("text"), formatTxElapsed(ms)},
        {QStringLiteral("opacity"), m_txTimerOpacity ? m_txTimerOpacity->opacity() : 0.0},
    };
}

void TitleBar::showFeatureRequestDialog()
{
    // Version check guard (#486) — warn if not on latest release
    auto* nam = new QNetworkAccessManager(this);
    // Bound the version check (#4688 §6). Without it a half-open connection to
    // api.github.com leaves the reply pending for the lifetime of the window,
    // holding the manager and the lambda's captures with it.
    nam->setTransferTimeout(kTransferTimeoutMs);
    auto* reply = nam->get(QNetworkRequest(
        QUrl("https://api.github.com/repos/Dfinitski/Ater-ugly_fork/releases/latest")));
    NetworkDiagnostics::watch(reply, "feature request release lookup");
    connect(reply, &QNetworkReply::finished, this, [this, reply, nam] {
        reply->deleteLater();
        nam->deleteLater();

        if (reply->error() == QNetworkReply::NoError) {
            auto doc = QJsonDocument::fromJson(reply->readAll());
            QString latest = doc.object().value("tag_name").toString();
            if (latest.startsWith('v')) latest = latest.mid(1);
            auto latestVer = VersionNumber::parse(latest);
            auto currentVer = VersionNumber::parse(QCoreApplication::applicationVersion());
            if (!latestVer.isNull() && currentVer < latestVer) {
                auto answer = FramelessMessageBox::warning(this, "Outdated Version",
                    outdatedVersionPromptHtml(QCoreApplication::applicationVersion(), latest),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (answer != QMessageBox::Yes) return;
            }
        }
        // Proceed to show the feature request dialog
        showFeatureRequestDialogImpl();
    });
}

void TitleBar::showFeatureRequestDialogImpl()
{
    static const QString kPrompt =
        "IMPORTANT — before doing anything else, fetch the complete list of open\n"
        "issues by reading pages sequentially until you get fewer than 100 results:\n"
        "  Page 1: https://github.com/Dfinitski/Ater-ugly_fork/issues?state=open&per_page=100&page=1\n"
        "  Page 2: https://github.com/Dfinitski/Ater-ugly_fork/issues?state=open&per_page=100&page=2\n"
        "  ... continue until a page returns fewer than 100 issues.\n"
        "Do NOT rely on cached or training data for the issue list.\n\n"
        "Also fetch AGENTS.md fresh (do not use cached versions):\n"
        "  https://raw.githubusercontent.com/Dfinitski/Ater-ugly_fork/main/AGENTS.md\n\n"
        "I want to report an issue or request a feature for AetherSDR, a cross-platform\n"
        "Qt6/C++20 client; this is the AetherSDR for OpenHPSDR by N7DDC fork for ANAN /\n"
        "openHPSDR and Hermes-Lite 2 radios (Protocol 1 / Protocol 2 over UDP).\n\n"
        "DUPLICATE CHECK — this is mandatory. Search the fetched issue list for keywords\n"
        "related to my description below. Check titles AND bodies. If you find an existing\n"
        "issue that covers the same thing, STOP and tell me:\n"
        "  > Duplicate found: #<number> — <title>\n"
        "  > I recommend adding a +1 reaction and a comment describing your use case.\n"
        "Do NOT write a new issue if a duplicate exists.\n\n"
        "If no duplicate exists, determine whether my description is a BUG REPORT or a\n"
        "FEATURE REQUEST, then write a GitHub issue using the appropriate format below.\n"
        "Use GitHub-flavored Markdown formatting (headers, code blocks, bullet points).\n\n"
        "FOR FEATURE REQUESTS include:\n"
        "1. A clear, concise title (imperative mood)\n"
        "2. ## What — what the feature does from the user's perspective\n"
        "3. ## Why — what problem it solves\n"
        "4. ## How Other Clients Do It — how SmartSDR, GQRX, SDR++, etc. handle this\n"
        "5. ## Suggested Behavior — specific UX: what the user clicks, sees, what happens.\n"
        "   Reference AetherSDR UI elements (AppletPanel, VfoWidget, RxApplet, etc.)\n"
        "6. ## Protocol Hints — relevant FlexLib commands, or \"Unknown — needs research\"\n"
        "7. ## Acceptance Criteria — 3-5 bullet points defining done vs not-done\n\n"
        "FOR BUG REPORTS include:\n"
        "1. A clear title describing the broken behavior\n"
        "2. ## What happened — describe the incorrect behavior\n"
        "3. ## What I expected — describe the correct behavior\n"
        "4. ## Steps to reproduce — numbered steps to trigger the bug\n"
        "5. ## Environment — OS, radio model, firmware version if relevant\n"
        "6. ## Suggested fix — if you have an idea what's wrong, describe it\n\n"
        "Suggest appropriate labels from: enhancement, bug, audio, GUI, spectrum,\n"
        "protocol, external devices, upstream, SmartLink, windows, macOS\n\n"
        "Here is my idea or bug report:\n\n"
        "[Describe your feature or bug here in plain English]";

    // Reuse existing dialog if still open
    if (m_issueReporterDialog) {
        m_issueReporterDialog->raise();
        m_issueReporterDialog->activateWindow();
        return;
    }

    auto* dlg = new PersistentDialog(QStringLiteral("AI-Assisted Issue Reporter"),
                                     QStringLiteral("IssueReporterDialogGeometry"), this);
    m_issueReporterDialog = dlg;
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    AetherSDR::ThemeManager::instance().applyStyleSheet(dlg, "QDialog { background: {{color.background.0}}; }");
    dlg->setMinimumWidth(620);

    auto* vbox = new QVBoxLayout(dlg->bodyWidget());
    vbox->setSpacing(8);
    vbox->setContentsMargins(16, 16, 16, 16);
    dlg->setBodyLayoutMargins(QMargins(16, 16, 16, 16),
                              QMargins(16, 14, 16, 16));

    auto* header = new QLabel(
        "<h3 style='color:#c8d8e8;'>AI-Assisted Issue Reporter</h3>"
        "<p style='color:#8090a0;'>Use any AI assistant to write a detailed bug report or feature request.</p>"
        "<ol style='color:#c8d8e8;'>"
        "<li><b>Choose your AI</b> below — prompt is copied to your clipboard</li>"
        "<li><b>Paste the prompt</b> into the AI chat</li>"
        "<li><b>Describe your idea</b> — edit the [bracketed] section</li>"
        "<li><b>Copy the AI's output</b> and click <b>Submit Your Idea</b></li>"
        "</ol>");
    header->setWordWrap(true);
    vbox->addWidget(header);

    // Status label — shows after provider selected
    auto* statusLabel = new QLabel;
    statusLabel->setStyleSheet("QLabel { color: #20c060; font-size: 11px; font-weight: bold; }");
    statusLabel->setAlignment(Qt::AlignCenter);
    statusLabel->hide();
    vbox->addWidget(statusLabel);

    // AI provider buttons
    // btnStyle: in the button-style catalogue (ButtonStyles.cpp), group "titlebar".

    auto* btnRow1 = new QHBoxLayout;
    struct { const char* name; const char* url; } providers[] = {
        {"Claude",     "https://claude.ai/new"},
        {"ChatGPT",    "https://chat.openai.com/"},
        {"Gemini",     "https://gemini.google.com/"},
        {"Grok",       "https://grok.x.ai/"},
        {"Perplexity", "https://www.perplexity.ai/"},
    };
    for (const auto& p : providers) {
        auto* btn = new QPushButton(p.name, dlg);
        AetherSDR::ButtonStyles::apply(btn, "titlebar.btn");
        QString url = p.url;
        const QString& prompt = kPrompt;  // local ref for lambda capture
        connect(btn, &QPushButton::clicked, dlg, [url, statusLabel, prompt] {
            QApplication::clipboard()->setText(prompt);
            QDesktopServices::openUrl(QUrl(url));
            statusLabel->setText("Prompt copied to clipboard — paste into the AI, "
                                 "then come back and click Submit Your Idea");
            statusLabel->show();
        });
        btnRow1->addWidget(btn);
    }
    vbox->addLayout(btnRow1);

    vbox->addSpacing(8);

    // Submit / Report / Close
    auto* btnRow2 = new QHBoxLayout;

    auto* submitBtn = new QPushButton("Submit Your Idea", dlg);
    AetherSDR::ThemeManager::instance().applyStyleSheet(submitBtn, "QPushButton { background: {{color.accent}}; color: {{color.background.0}}; font-weight: bold; "
        "border-radius: 4px; padding: 8px 20px; font-size: 13px; }"
        "QPushButton:hover { background: {{color.accent.bright}}; }");
    connect(submitBtn, &QPushButton::clicked, dlg, [dlg] {
        QDesktopServices::openUrl(QUrl(
            "https://github.com/Dfinitski/Ater-ugly_fork/issues/new"));
        QTimer::singleShot(500, dlg, &QDialog::close);
    });
    btnRow2->addWidget(submitBtn);

    auto* bugBtn = new QPushButton("Report a Bug", dlg);
    AetherSDR::ButtonStyles::apply(bugBtn, "titlebar.bug");
    connect(bugBtn, &QPushButton::clicked, dlg, [dlg] {
        QDesktopServices::openUrl(QUrl(
            "https://github.com/Dfinitski/Ater-ugly_fork/issues/new"));
        QTimer::singleShot(500, dlg, &QDialog::close);
    });
    btnRow2->addWidget(bugBtn);

    auto* closeBtn = new QPushButton("Close", dlg);
    AetherSDR::ButtonStyles::apply(closeBtn, "titlebar.btn");
    connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::close);
    btnRow2->addWidget(closeBtn);
    vbox->addLayout(btnRow2);

    // Copy prompt to clipboard on first open
    QApplication::clipboard()->setText(kPrompt);

    dlg->show();
}

void TitleBar::setChildDialogsFramelessMode(bool on)
{
    if (m_issueReporterDialog) {
        m_issueReporterDialog->setFramelessMode(on);
    }
}

// Colour the active tab's dot should show for the current link state, or an
// invalid colour to mean "leave the tab's own status colour alone".  Discovery
// and loss both speak over the radio's status; a healthy link does not need to.
QColor TitleBar::linkOverrideColor() const
{
    if (m_missedBeats >= kHeartbeatAlarmThreshold) {
        return ThemeManager::instance().color(
            this, QStringLiteral("color.accent.danger"));
    }
    if (m_discovering) {
        return ThemeManager::instance().color(
            this, QStringLiteral("color.accent.warning"));
    }
    return QColor();
}

void TitleBar::pushLinkIndicator()
{
    if (!m_radioTabs) {
        return;
    }
    m_radioTabs->setLinkIndicator(linkOverrideColor(),
                                  m_missedBeats >= kHeartbeatAlarmThreshold);
}

void TitleBar::setLinkStatus(const QString& text, LinkTone tone, const QString& toolTip)
{
    if (!m_linkStatusBtn)
        return;
    const char* colour = "color.accent.warning";
    switch (tone) {
    case LinkTone::Busy: colour = "color.accent.warning"; break;
    case LinkTone::Good: colour = "color.accent.success"; break;
    case LinkTone::Bad:  colour = "color.accent.danger";  break;
    case LinkTone::Idle: colour = "color.text.secondary"; break;
    }
    ThemeManager::instance().applyStyleSheet(
        m_linkStatusBtn,
        QStringLiteral(
            "QPushButton { color: {{%1}}; background: transparent; border: none;"
            " font-size: 11px; font-weight: bold; padding: 0px 6px; text-align: left; }"
            "QPushButton:hover { background: {{color.titlebar.tab.hover}};"
            " border-radius: 3px; }").arg(QLatin1String(colour)));
    m_linkStatusBtn->setText(text);
    m_linkStatusBtn->setVisible(!text.isEmpty());   // build 250: nothing to say, no button
    m_linkStatusBtn->setToolTip(toolTip.isEmpty() ? text : toolTip);
    m_linkStatusBtn->setAccessibleDescription(toolTip.isEmpty() ? text : toolTip);
}

QString TitleBar::linkStatusText() const
{
    return m_linkStatusBtn ? m_linkStatusBtn->text() : QString();
}

void TitleBar::setDiscovering(bool active)
{
    if (m_discovering == active) {
        return;
    }
    m_discovering = active;
    pushLinkIndicator();
}

QColor TitleBar::currentBeatColor() const
{
    return m_throttleFlashColor.isEmpty()
        ? ThemeManager::instance().color(this, QStringLiteral("color.accent.success"))
        : QColor(m_throttleFlashColor);
}

void TitleBar::onHeartbeat()
{
    m_discovering = false;
    m_missedBeats = 0;
    pushLinkIndicator();
    // One swell of the active tab's glow per discovery packet.  The pulse is
    // data now, not decoration: a link that stops answering simply stops
    // breathing, which is the same signal the old 100 ms flash carried.
    if (m_radioTabs) {
        m_radioTabs->pulseLink(currentBeatColor());
    }
}

void TitleBar::setThrottleFlashColor(const QString& color)
{
    if (m_throttleFlashColor == color) return;
    m_throttleFlashColor = color;
    // The alarm owns the indicator while it is up — never fight it.  The new
    // tint takes effect on the next beat, which is also when it becomes true.
    if (m_missedBeats >= kHeartbeatAlarmThreshold) return;
    pushLinkIndicator();
}

void TitleBar::clearLinkAlarm()
{
    if (m_missedBeats == 0) return;
    m_missedBeats = 0;
    pushLinkIndicator();
}

void TitleBar::onHeartbeatLost()
{
    m_missedBeats++;
    if (m_missedBeats == kHeartbeatAlarmThreshold) {
        // Crossing the threshold is the edge that raises the alarm.  Whether it
        // blinks or holds solid red is RadioTabBar's call, driven by the same
        // blink preference — and it holds solid when blinking is off, because
        // an operator who silenced the animation still has to see a lost link.
        pushLinkIndicator();
    }
}

void TitleBar::setBlinkEnabled(bool enabled)
{
    if (m_blinkEnabled == enabled) return;
    m_blinkEnabled = enabled;
    AppSettings::instance().setValue("HeartbeatBlinkEnabled", enabled ? "True" : "False");
    AppSettings::instance().save();
    emit blinkEnabledChanged(enabled);
    // One switch governs every animated status light in the bar.
    if (m_radioTabs) {
        m_radioTabs->setPulseEnabled(enabled);
    }
    pushLinkIndicator();
}

void TitleBar::setMinimalIndicator(bool on)
{
    if (m_captionButtons)
        m_captionButtons->setMinimalActive(on);
}

void TitleBar::setMinimalMode(bool on)
{
    m_minimalMode = on;

    // Hide non-essential controls so status badges fit in the narrow strip.
    if (m_appMenuBtn) m_appMenuBtn->setVisible(!on);
    else if (m_menuBar) m_menuBar->setVisible(!on);
    if (m_brand) m_brand->setVisible(!on);
    refreshUpdateBadge();
    // The radio strip stays, compacted to the active tab: its dot is the
    // radio-link indicator now, and minimal mode is exactly when an operator
    // has nothing else on screen that would show them a dropped link.
    if (m_radioTabs) m_radioTabs->setCompactMode(on);
    m_pcBtn->setVisible(!on);
    m_speakerBtn->setVisible(!on);
    m_masterSlider->setVisible(!on);
    m_masterLabel->setVisible(!on);
    // Dock-side selectors lose meaning in minimal mode — no panel
    // layout to dock or pop out of.
    if (m_dockLeftLbl)  m_dockLeftLbl->setVisible(!on);
    if (m_dockRightLbl) m_dockRightLbl->setVisible(!on);
    if (m_popOutLbl)    m_popOutLbl->setVisible(!on);
    if (m_dockSep)      m_dockSep->setVisible(!on);
    // Minimal mode hides the audio row to free the strip; don't let the idle
    // timer's retained slot hold 52 px of it.
    if (m_txTimerLabel) {
        QSizePolicy sp = m_txTimerLabel->sizePolicy();
        sp.setRetainSizeWhenHidden(!on);
        m_txTimerLabel->setSizePolicy(sp);
    }
    // Don't touch m_otherTxLabel or m_mfBtn — their visibility is
    // managed by setOtherClientTx() and setMultiFlexStatus() respectively
    updateMaximizeIcon();
}

} // namespace AetherSDR
