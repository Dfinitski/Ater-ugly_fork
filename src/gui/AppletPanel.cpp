#include "AppletPanel.h"
#include "containers/ContainerManager.h"
#include "containers/ContainerTitleBar.h"
#include "containers/ContainerWidget.h"
#include "GuardedSlider.h"
#include "ComboStyle.h"
#include "RxApplet.h"
#include "SMeterWidget.h"
#include "AnanMultiMeterWidget.h"
#include "CrossNeedleMeterApplet.h"
#include "CrossNeedleMeterSettings.h"
#include "VuMeterSettings.h"
#include "TunerApplet.h"
#include "AmpApplet.h"
#include "AcomApplet.h"
#include "SpeApplet.h"
#include "VkampApplet.h"
#include "Kpa500Applet.h"
#include "Kat500Applet.h"
#include "Kxpa100Applet.h"
#include "Kpa1500Applet.h"
#include "RfkitApplet.h"
#include "LpMeterApplet.h"
#include "TxApplet.h"
#include "PhoneCwApplet.h"
#include "EqApplet.h"
#include "WfmApplet.h"
#include "MiniPanApplet.h"
#include "WaveApplet.h"
#include "ClientEqApplet.h"
#include "ClientCompApplet.h"
#include "ClientGateApplet.h"
#include "ClientDeEssApplet.h"
#include "ClientTubeApplet.h"
#include "ClientPuduApplet.h"
#include "ClientReverbApplet.h"
#include "ClientRxDspApplet.h"
#include "ClientChainApplet.h"
#include "CatControlApplet.h"
#include "DrmApplet.h"
#include "DaxApplet.h"
#include "TciApplet.h"
#include "DaxIqApplet.h"
#include "AntennaGeniusApplet.h"
#include "ShackSwitchApplet.h"
#include "GreenHeronApplet.h"
#include "RotatorApplet.h"   // ANAN fork build 1218
#include "ProfileSwitcherApplet.h"
#ifdef HAVE_RADE
#include "RadeApplet.h"
#endif
#include "CwApplet.h"
#include "BandApplet.h"   // build 858
#include "DetachedFlagApplet.h"   // build 864
#include "ExtraButtonsApplet.h"   // build 868
#include "OdysseyFwUpdaterApplet.h"   // build 900
#include "PsApplet.h"
#include "DivApplet.h"   // build 1184
#include "FmApplet.h"    // build 1230
#include "RecApplet.h"   // build 1240
#ifdef HAVE_MQTT
#include "MqttApplet.h"
#endif
#include "models/SliceModel.h"
#include <QAction>
#include <QActionGroup>
#include <QWidgetAction>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QLabel>
#include <QMenu>
#include "core/AppSettings.h"
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QFrame>
#include <QDrag>
#include <QMimeData>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QScrollBar>
#include <QPainter>
#include <QPixmap>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QShowEvent>
#include <QHideEvent>
#include <algorithm>
#include "core/LogManager.h"
#include "core/ThemeManager.h"
#include "FavoritesPickerDialog.h"

namespace AetherSDR {

namespace {

namespace MeterSettings = VuMeterSettingsCodec;
namespace PowerMeterSettings = CrossNeedleMeterSettingsCodec;

MeterSettings::Snapshot loadVuMeterSettings()
{
    AppSettings& appSettings = AppSettings::instance();
    if (appSettings.contains(MeterSettings::kSettingsKey)) {
        const QByteArray raw =
            appSettings.value(MeterSettings::kSettingsKey, QString())
                .toString().toUtf8();
        QString error;
        MeterSettings::LegacyCrossNeedle legacyCrossNeedle;
        const MeterSettings::Snapshot settings =
            MeterSettings::decode(raw, &error, &legacyCrossNeedle);
        const int storedVersion = QJsonDocument::fromJson(raw).object()
                                      .value(QStringLiteral("version")).toInt();
        if (!error.isEmpty()) {
            qCWarning(lcGui).noquote()
                << "AppletPanel: ignoring invalid VuMeter settings:"
                << error;
        } else if (storedVersion < MeterSettings::kVersion) {
            // Version 1 temporarily combined both meters. Move that PWR theme
            // first, then rewrite either legacy version as the version-3
            // standard-only object with the established Aether face. Queue
            // every value before one save so AppSettings changes atomically.
            if (legacyCrossNeedle.present
                && !appSettings.contains(PowerMeterSettings::kSettingsKey)) {
                const PowerMeterSettings::Snapshot powerSettings =
                    PowerMeterSettings::migrateLegacyTheme(
                        legacyCrossNeedle.faceTheme);
                appSettings.setValue(PowerMeterSettings::kSettingsKey,
                                     PowerMeterSettings::encode(powerSettings));
            }
            appSettings.setValue(MeterSettings::kSettingsKey,
                                 MeterSettings::encode(settings));
            appSettings.save();
        }
        return settings;
    }

    // One-time migration into the packed, versioned client-visual settings
    // object. After this point all meter choices are committed together.
    const int legacyTxSelect =
        appSettings.value(QStringLiteral("SMeter_TxSelect"), 0).toInt();
    const int legacyRxSelect =
        appSettings.value(QStringLiteral("SMeter_RxSelect"), 0).toInt();
    const bool legacyPeakHoldEnabled =
        appSettings.value(QStringLiteral("PeakHoldEnabled"), QStringLiteral("False"))
            .toString() == QStringLiteral("True");
    const QString legacyDecay =
        appSettings.value(QStringLiteral("PeakDecayRate"),
                          QStringLiteral("Medium")).toString();
    const MeterSettings::Snapshot settings = MeterSettings::migrateLegacy(
        legacyTxSelect, legacyRxSelect, legacyPeakHoldEnabled, legacyDecay);
    appSettings.setValue(MeterSettings::kSettingsKey,
                         MeterSettings::encode(settings));
    appSettings.remove(QStringLiteral("SMeter_TxSelect"));
    appSettings.remove(QStringLiteral("SMeter_RxSelect"));
    appSettings.remove(QStringLiteral("PeakHoldEnabled"));
    appSettings.remove(QStringLiteral("PeakDecayRate"));
    appSettings.save();
    return settings;
}

// Padding at the bottom of the scroll range so the last docked tile never rests
// flush against the viewport edge. Belongs to the scroll area because overflow
// depends on which tiles are open; when content is shorter, addStretch(1)
// below absorbs the slack.
constexpr int kStackBottomMargin = 8;

} // namespace

const QStringList AppletPanel::kDefaultOrder = {
    // ANAN-100D port: PHNE, MTR, HLTH and CLOCK removed (operator, 30.10).
    "PWR", "RX", "WFM", "TUN", "AMP", "TX", "P/CW", "EQ", "WAVE", "TXDSP", "CAT", "DAX", "TCI", "IQ", "DRM", "PROF", "AG", "SS", "BAND"   // build 858: BAND in GHE's place
};

// ── Drop-aware scroll area ──────────────────────────────────────────────────

class AppletDropArea : public QScrollArea {
public:
    // ANAN fork build 894: `second` -- the area of the second side panel
    // (two-panel mode), parented to that panel's widget.
    AppletDropArea(AppletPanel* panel, QWidget* parent = nullptr, bool second = false)
        : QScrollArea(parent ? parent : panel), m_panel(panel), m_second(second) {
        setAcceptDrops(true);
        // Opt out of the app-wide touch-scroll hook: applets are rearranged by
        // touch-dragging them, which QScroller would swallow as a scroll.
        setProperty("_aetherNoTouchScroll", true);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* ev) override {
        if (ev->mimeData()->hasFormat("application/x-aethersdr-applet"))
            ev->acceptProposedAction();
    }

    void dragMoveEvent(QDragMoveEvent* ev) override {
        if (!ev->mimeData()->hasFormat("application/x-aethersdr-applet")) return;
        ev->acceptProposedAction();
        m_panel->placeDropIndicator(ev->position().toPoint().y() + verticalScrollBar()->value(),
                                    m_second);
    }

    void dragLeaveEvent(QDragLeaveEvent*) override {
        m_panel->m_dropIndicator->setVisible(false);
    }

    void dropEvent(QDropEvent* ev) override {
        m_panel->m_dropIndicator->setVisible(false);
        if (!ev->mimeData()->hasFormat("application/x-aethersdr-applet")) return;

        QString draggedId = QString::fromUtf8(ev->mimeData()->data("application/x-aethersdr-applet"));
        int localY = ev->position().toPoint().y() + verticalScrollBar()->value();
        int dropIdx = m_panel->dropIndexFromY(localY, m_second);

        // Find the dragged applet's current index.  Composite tiles
        // (e.g. TXDSP) set ContainerWidget::setDragId() at construction
        // so the drag MIME payload matches AppletEntry.id directly — no
        // fallback lookup needed (#3057, supersedes #1836 workaround).
        int srcIdx = -1;
        for (int i = 0; i < m_panel->m_appletOrder.size(); ++i) {
            if (m_panel->m_appletOrder[i].id == draggedId) { srcIdx = i; break; }
        }
        if (srcIdx < 0) return;

        // No canvas-return branch here (review m10): phase 5 replaced the
        // canvas title-bar QDrag with the live gesture stream, so a canvas
        // item can no longer arrive as a QDrag drop — returns flow through
        // WorkspaceCanvas::itemDraggedOut and the controller's return
        // target instead.

        // Build 894: the move (and, in two-panel mode, the side) in one place.
        m_panel->moveEntryTo(srcIdx, dropIdx, m_second);

        ev->acceptProposedAction();
    }

private:
    AppletPanel* m_panel;
    bool m_second{false};
};

// ── AppletPanel ──────────────────────────────────────────────────────────────

AppletPanel::AppletPanel(QWidget* parent) : QWidget(parent)
{
    // Parent container for every applet hosted in this rail.  Each
    // individual applet declares its own child scope ("applet.tx",
    // "applet.rx", …) inside its own constructor so widgets inside
    // an applet inherit applet.<name> → applet → root.
    theme::setContainer(this, QStringLiteral("applet"));

    // The docked panel paints its own background, and must.  MainWindow's
    // paintEvent is the only other thing filling a region the widget tree
    // leaves bare, and Qt excludes native children (the QRhi panadapter) from
    // that backdrop entirely — so during a dock flip the strip a panel slides
    // over can be left unpainted.  The window is opaque now (WindowChrome
    // clears WA_TranslucentBackground), so that strip shows stale pixels
    // rather than the desktop, but it is the same hole.  The FLOATING panel
    // has always been opaque (its window sets WA_StyledBackground); this
    // gives the docked panel the same guarantee instead of leaving it
    // dependent on whatever happens to be painted underneath.
    setObjectName(QStringLiteral("appletPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    // Scoped to this widget by object name so the rule cannot cascade into
    // the applets, which own their own surfaces.
    ThemeManager::instance().applyStyleSheet(
        this,
        QStringLiteral("QWidget#appletPanel { background: {{color.background.app}}; }"));

    setFixedWidth(kPanelWidth);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top button bar: kFavoriteCount (5) favourite buttons in one row plus a
    // drawer toggle (▾/▴) revealing every other button; right-click opens the
    // picker. Every button is created in the drawer; applyBarLayout() then lifts
    // the favourites into m_favRow (see registerBarButton()). Colours resolve
    // through ThemeManager so the bar re-themes live.
    const QString kBarContainerStyle =
        QStringLiteral("QWidget#barContainer { background: {{color.background.0}}; }");
    const QString kBarBtnStyle =
        QStringLiteral(
            "QPushButton { background: {{color.background.1}}; "
            "border: 1px solid {{color.background.2}}; border-radius: 3px; "
            "padding: 2px 3px; font-size: 11px; font-weight: bold; "
            "color: {{color.text.primary}}; }"
            "QPushButton:hover { background: {{color.background.2}}; }"
            // Active/checked state mirrors the kBlueActive style used by
            // the RxApplet filter-preset buttons (1.8K/2.1K/…): dim cyan
            // fill, light text, slightly brighter outline.
            "QPushButton:checked { background: {{color.accent.dim}}; "
            "color: {{color.text.primary}}; "
            "border: 1px solid {{color.accent.bright}}; }"
            "QPushButton:disabled { color: {{color.text.disabled}}; "
            "border-color: {{color.background.1}}; }"
            "QPushButton#kpa500BarButton { font-size: 10px; }");

    m_favRow = new QWidget;
    m_favRow->setObjectName("barContainer");
    ThemeManager::instance().applyStyleSheet(m_favRow, kBarContainerStyle + kBarBtnStyle);
    m_favLayout = new QGridLayout(m_favRow);
    m_favLayout->setContentsMargins(2, 3, 2, 3);
    m_favLayout->setSpacing(2);
    root->addWidget(m_favRow);

    m_drawer = new QWidget;
    m_drawer->setObjectName("barContainer");
    ThemeManager::instance().applyStyleSheet(m_drawer, kBarContainerStyle + kBarBtnStyle +
        QStringLiteral("QWidget#barContainer { border-bottom: 1px solid {{color.border.subtle}}; }"));
    m_drawerLayout = new QGridLayout(m_drawer);
    m_drawerLayout->setContentsMargins(2, 0, 2, 3);
    m_drawerLayout->setSpacing(2);
    m_drawer->hide();
    root->addWidget(m_drawer);

    // Drawer toggle button — always occupies the last slot of the
    // favorites row.  Right-click also opens the favorites picker
    // so users can reach it without clicking through to find a favorite.
    // Uses full-size triangle glyphs (▼/▲) at a larger font size so the
    // affordance reads at panel-bar scale; the small caret glyphs (▾/▴)
    // were nearly invisible at the bar's 11px default.
    m_drawerToggleBtn = new QPushButton(QString::fromUtf8("\xe2\x96\xbc"), m_favRow); // ▼
    m_drawerToggleBtn->setCheckable(true);
    m_drawerToggleBtn->setToolTip("Show / hide additional buttons\nRight-click: customize favorites");
    m_drawerToggleBtn->setAccessibleName("Toggle button drawer");
    m_drawerToggleBtn->setAccessibleDescription(
        "Show or hide the panel of non-favorite buttons");
    m_drawerToggleBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_drawerToggleBtn->setFixedHeight(20);
    m_drawerToggleBtn->setStyleSheet("QPushButton { font-size: 14px; padding: 0px; }");
    m_drawerToggleBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_drawerToggleBtn, &QPushButton::toggled,
            this, &AppletPanel::setDrawerOpen);
    connect(m_drawerToggleBtn, &QWidget::customContextMenuRequested,
            this, [this](const QPoint&){ openFavoritesPicker(); });

    // Phase 4a (#1713) — container system groundwork.  Created early
    // so the S-Meter (and any future root-level containers) can wrap
    // themselves here.  The root "sidebar" container is a hidden peer
    // reserved for later phases; existing applets still live in the
    // legacy m_stack alongside it.
    m_containerMgr = new ContainerManager(this);
    m_rootSidebar = m_containerMgr->createContainer("sidebar", "Sidebar");
    m_rootSidebar->titleBar()->setCloseButtonVisible(false);
    m_rootSidebar->hide();

    // ── S-Meter section (wrapped in a ContainerWidget like every
    //    other applet — #1713 Phase 4d) ─────────────────────────────
    auto* sMeterContent = new QWidget;
    auto* contentLayout = new QVBoxLayout(sMeterContent);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    m_sMeter = new SMeterWidget(sMeterContent);
    m_sMeter->setObjectName(QStringLiteral("standardSMeter"));
    m_sMeter->setAccessibleName("S-Meter");
    m_sMeter->setAccessibleDescription(
        "Signal strength meter, shows S-units or TX power");
    m_sMeter->setContextMenuPolicy(Qt::CustomContextMenu);
    contentLayout->addWidget(m_sMeter);

    const MeterSettings::Snapshot meterSettings = loadVuMeterSettings();
    m_vuTxSelect = meterSettings.txSelect;
    m_vuRxSelect = meterSettings.rxSelect;
    m_vuPeakHoldEnabled = meterSettings.peakHoldEnabled;
    m_vuPeakDecayRate = meterSettings.peakDecayRate;
    m_vuFaceTheme = MeterSettings::normalizeFaceTheme(meterSettings.faceTheme);

    m_sMeter->setFaceTheme(analogMeterFaceThemeFromId(
        m_vuFaceTheme, AnalogMeterFaceTheme::AetherDefault));
    // ANAN fork build 811: the Icom vintage photo face. Build 814 (operator,
    // 27.11): set in View > Appearance > Meters, off by default.
    m_sMeter->setPhotoFace(AppSettings::instance()
        .value(QStringLiteral("SMeterPhotoFace"), QStringLiteral("False")).toString()
        == QStringLiteral("True"));
    m_sMeter->setPhotoVariant(AppSettings::instance()
        .value(QStringLiteral("SMeterPhotoVariant"), QStringLiteral("dark")).toString()
        == QStringLiteral("light") ? 1 : 0);   // build 816
    m_sMeter->setTxMode(MeterSettings::txMeterItems()[m_vuTxSelect]);
    m_sMeter->setRxMode(MeterSettings::rxMeterItems()[m_vuRxSelect]);
    m_sMeter->setPeakHoldEnabled(m_vuPeakHoldEnabled);
    m_sMeter->setPeakDecayRate(m_vuPeakDecayRate);
    if (m_vuPeakDecayRate == QStringLiteral("Fast")) {
        m_sMeter->setPeakHoldTimeMs(200);
    } else if (m_vuPeakDecayRate == QStringLiteral("Slow")) {
        m_sMeter->setPeakHoldTimeMs(1000);
    } else {
        m_sMeter->setPeakHoldTimeMs(500);
    }

    connect(m_sMeter, &QWidget::customContextMenuRequested,
            this, [this](const QPoint& position) {
                showStandardMeterContextMenu(m_sMeter, position);
            });

    // ANAN fork build 680 (operator, 24.11): a multi meter as the other face
    // of this S-meter, chosen in its right-click menu ("Meter"). Both widgets
    // get every reading; only the chosen one is shown. Build 735: the fork's
    // own linear multi meter (AnanMultiMeterWidget.h) -- every reading at
    // once, so no TX Select of its own.
    {
        auto& st = AppSettings::instance();
        m_ananMm = new AnanMultiMeterWidget(sMeterContent);
        m_ananMm->setContextMenuPolicy(Qt::CustomContextMenu);
        m_ananMm->setFace(st.value(QStringLiteral("AnanMmFace"), QStringLiteral("Light")).toString()
                              == QLatin1String("Dark")
                          ? AnanMultiMeterWidget::Face::Dark : AnanMultiMeterWidget::Face::Light);
        // Build 739: "Shadow TX scales" (right-click menu), on by default.
        m_ananMm->setShadowTxScales(
            st.value(QStringLiteral("AnanMmShadowTx"), QStringLiteral("True")).toString() == QLatin1String("True"));
        contentLayout->addWidget(m_ananMm);
        connect(m_ananMm, &QWidget::customContextMenuRequested,
                this, [this](const QPoint& position) {
                    showStandardMeterContextMenu(m_ananMm, position);
                });
        m_ananMmShown = st.value(QStringLiteral("AnanMeterStyle"), QStringLiteral("Aether")).toString()
                        == QLatin1String("AnanMM");
        applyMeterStyle();
    }

    // One-shot migration: legacy Applet_ANLG visibility key → Applet_VU.
    // Run before reading Applet_VU so the first launch after upgrade
    // picks up the user's prior on/off state.
    {
        auto& s = AppSettings::instance();
        if (!s.contains("Applet_VU") && s.contains("Applet_ANLG")) {
            s.setValue("Applet_VU", s.value("Applet_ANLG", "True").toString());
            s.remove("Applet_ANLG");
        }
    }

    // Wrap the S-Meter content in a container and park it at the top
    // of the sidebar (outside the reorderable applet stack).  The
    // container's own titlebar provides drag/float/close; the VU
    // tray button toggles its visibility.
    m_sMeterContainer = m_containerMgr->createContainer("VU", "S-Meter");
    m_sMeterContainer->setContent(sMeterContent);
    connect(m_sMeterContainer, &ContainerWidget::dockModeChanged,
            m_sMeter, [this](ContainerWidget::DockMode mode) {
                // Canvas takes the floating presentation (8600 field
                // report: an item resized on the canvas kept the rail's
                // Fixed vertical policy and refused to grow — the meter
                // must fill the rect the operator drew, exactly as it
                // fills a pop-out window).
                m_sMeter->setFloating(
                    mode != ContainerWidget::DockMode::PanelDocked);
                m_ananMm->setFloating(   // build 680
                    mode != ContainerWidget::DockMode::PanelDocked);
                // ANAN-100D port: width clamp only while docked (see eventFilter).
                if (mode != ContainerWidget::DockMode::PanelDocked)
                    m_sMeterContainer->setMaximumWidth(QWIDGETSIZE_MAX);
                else if (m_scrollArea)
                    m_sMeterContainer->setMaximumWidth(m_scrollArea->viewport()->width());
            });
    const bool sMeterOn = AppSettings::instance()
        .value("Applet_VU", "True").toString() == "True";
    m_sMeterContainer->setContainerVisible(sMeterOn);
    // ANAN fork build 734 (operator, 25.11: "it would be right if the scroll
    // bar went up to the top of the S-meter panel -- then this problem
    // [build 733: docked left, the applets shifted by the bar while the
    // S-Meter kept the edge] would not exist"; the S-Meter stays put). The
    // S-Meter and the scroll area are one column, the scroll bar runs beside
    // the whole column: [column | bar] docked right, [bar | column] docked
    // left. The S-Meter is docked in the column (ContainerManager re-docks
    // into its parent's box layout, i.e. the column).
    m_meterColumn = new QWidget(this);
    auto* meterCol = new QVBoxLayout(m_meterColumn);
    meterCol->setContentsMargins(0, 0, 0, 0);
    meterCol->setSpacing(0);
    meterCol->addWidget(m_sMeterContainer);
    m_scrollRow = new QHBoxLayout;
    m_scrollRow->setContentsMargins(0, 0, 0, 0);
    m_scrollRow->setSpacing(0);
    m_scrollRow->addWidget(m_meterColumn, 1);
    root->addLayout(m_scrollRow, 1);
    // ANAN fork build 1210: shown in place of the column while no applet is
    // open, so the buttons stay at the top of a docked panel.
    m_emptyFiller = new QWidget(this);
    m_emptyFiller->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    m_emptyFiller->hide();
    root->addWidget(m_emptyFiller, 1);

    // ── Scrollable applet stack (drop-aware) ────────────────────────────────
    m_scrollArea = new AppletDropArea(this);   // reparented into the column by addWidget
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // ANAN-100D port (operator, 31.10): the scroll bar always shown and lit
    // (the handle no longer dims at rest; hover/drag brightens it further),
    // 1.5x wider (12 -> 18 px).
    // Build 734: the area's own bar is off -- it still carries the range and
    // the value -- and m_vBar, beside the S-Meter too, shows and drives it.
    m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setWidgetResizable(true);
    m_vBar = new QScrollBar(Qt::Vertical, this);
    m_vBar->setObjectName(QStringLiteral("appletPanelScrollBar"));
    m_scrollRow->addWidget(m_vBar);
    if (auto* inner = m_scrollArea->verticalScrollBar()) {
        const auto syncRange = [this, inner] {
            m_vBar->setRange(inner->minimum(), inner->maximum());
            m_vBar->setPageStep(inner->pageStep());
            m_vBar->setSingleStep(inner->singleStep());
            // Nothing to scroll: the handle fills the track, as the
            // always-on bar showed it before.
            m_vBar->setEnabled(inner->maximum() > inner->minimum());
        };
        connect(inner, &QScrollBar::rangeChanged, m_vBar, syncRange);
        connect(inner, &QScrollBar::valueChanged, m_vBar, &QScrollBar::setValue);
        connect(m_vBar, &QScrollBar::valueChanged, inner, &QScrollBar::setValue);
        syncRange();
    }
    // Handle dims to #2a3a4a at rest, brightens to #4a6880 on hover/drag.
    // 500 ms delay before dimming back so quick drags don't flicker.
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_vBar, "QScrollBar:vertical { background: {{color.background.0}}; width: 18px; }"
        // ANAN fork build 467 (operator, 16.11): the handle 10 % narrower on each
        // side (2 of the bar's 18 px), the background showing in the gap.
        // Build 468 ("still wide, again 10 %"): 4 px each side, a 10 px handle.
        "QScrollBar::handle:vertical { background: #4a6880; border-radius: 5px; min-height: 30px;"
        " margin: 0px 4px; }"
        "QScrollBar::handle:vertical[active=\"true\"] { background: #6a90b0; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }");

    if (auto* sb = m_vBar) {
        sb->setProperty("active", false);
        sb->installEventFilter(this);
    }
    m_scrollDimTimer = new QTimer(this);
    m_scrollDimTimer->setSingleShot(true);
    m_scrollDimTimer->setInterval(500);
    connect(m_scrollDimTimer, &QTimer::timeout, this,
            [this]() { setScrollHandleActive(false); });

    // Override sizeHint/minimumSizeHint so QScrollArea::setWidgetResizable
    // always sizes this container to the viewport width rather than "sticking"
    // at the AppletPanel's fixed width (260px).  Without this, the VBox layout's
    // sizeHint stays at 260px after the initial layout pass, and the 12px
    // scrollbar track (always visible) pushes the viewport to 248px — but Qt
    // keeps the container at max(248, sizeHint=260)=260px, silently clipping
    // the right 12px of every applet header (including the × close button).
    struct FlexContainer : QWidget {
        using QWidget::QWidget;
        QSize sizeHint() const override
            { return QSize(0, QWidget::sizeHint().height()); }
        QSize minimumSizeHint() const override
            { return QSize(0, QWidget::minimumSizeHint().height()); }
    };
    auto* container = new FlexContainer;
    m_stack = new QVBoxLayout(container);
    // ANAN-100D port (fix): with the default constraint the layout writes its
    // minimum WIDTH into the container's explicit minimumSize(), and
    // QScrollArea sizes a resizable widget to max(viewport, minimumSize()) --
    // the FlexContainer overrides above never get a say. Whenever the vertical
    // scroll bar appears (the stack got taller than the viewport, e.g. after
    // opening the button drawer) the viewport loses 12 px, the container stays
    // at the old width and every applet is pushed off the right edge. Without
    // the constraint QScrollArea falls back to minimumSizeHint() (width 0,
    // height from the layout), so the container always matches the viewport
    // width and vertical scrolling is unchanged.
    m_stack->setSizeConstraint(QLayout::SetNoConstraint);
    m_stack->setContentsMargins(0, 0, 0, kStackBottomMargin);
    m_stack->setSpacing(0);
    // Stretch factor 1 (not the default 0) so all surplus vertical space is
    // routed to this trailing spacer.  With a factor-0 spacer, Qt distributes
    // surplus equally among every item whose expandingDirections() includes
    // Vertical — which is any tile whose body contains a vertically-expanding
    // child — parking a blank band below those headers (#3461/#4098).  A
    // non-zero factor here pins every container to its sizeHint and collects
    // the slack at the bottom, regardless of a tile's internal size policy.
    m_stack->addStretch(1);
    m_scrollArea->setWidget(container);
    // ANAN-100D port: the S-Meter sits above the scroll area, so it used to
    // keep the panel's full 260 px while every applet below lost 12 px to the
    // vertical scroll bar -- the top tile stuck out on the right. Hold it to
    // the viewport width, i.e. the width the applets below actually get.
    m_scrollArea->viewport()->installEventFilter(this);
    // ANAN-100D port: a child's minimum changing posts LayoutRequest here.
    container->installEventFilter(this);
    meterCol->addWidget(m_scrollArea, 1);

    // Drop indicator line (cyan, hidden by default)
    m_dropIndicator = new QWidget(container);
    m_dropIndicator->setFixedHeight(2);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_dropIndicator, "background: {{color.accent}};");
    m_dropIndicator->hide();

    // ANAN fork build 1210: an empty panel -- no scroll, the height of the
    // buttons (updateEmptyState). Checked a few times a second: an applet
    // comes and goes by many paths (its button, its X, the canvas, a pop-out,
    // a capability), and the check is a walk over a few dozen widgets.
    m_emptyTimer = new QTimer(this);
    m_emptyTimer->setInterval(300);
    connect(m_emptyTimer, &QTimer::timeout, this, [this] { updateEmptyState(); });
    m_emptyTimer->start();

    // ── ANAN fork build 894: the second side panel (two-panel mode) ────────
    // Its own column of tiles on the other side of the panadapter, without
    // the button bar and the S-Meter. MainWindow puts it into the splitter;
    // it is hidden (and out of the splitter) in one-panel mode.
    {
        m_second = new QWidget(this);
        m_second->setObjectName(QStringLiteral("appletPanel2"));
        m_second->setAttribute(Qt::WA_StyledBackground, true);
        theme::setContainer(m_second, QStringLiteral("applet"));
        ThemeManager::instance().applyStyleSheet(
            m_second,
            QStringLiteral("QWidget#appletPanel2 { background: {{color.background.app}}; }"));
        m_second->setFixedWidth(kPanelWidth);
        m_scrollRow2 = new QHBoxLayout(m_second);
        m_scrollRow2->setContentsMargins(0, 0, 0, 0);
        m_scrollRow2->setSpacing(0);
        m_scrollArea2 = new AppletDropArea(this, m_second, /*second=*/true);
        m_scrollArea2->setFrameShape(QFrame::NoFrame);
        m_scrollArea2->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_scrollArea2->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_scrollArea2->setWidgetResizable(true);
        m_vBar2 = new QScrollBar(Qt::Vertical, m_second);
        m_vBar2->setObjectName(QStringLiteral("appletPanelScrollBar2"));
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_vBar2,
            "QScrollBar:vertical { background: {{color.background.0}}; width: 18px; }"
            "QScrollBar::handle:vertical { background: #4a6880; border-radius: 5px; min-height: 30px;"
            " margin: 0px 4px; }"
            "QScrollBar::handle:vertical[active=\"true\"] { background: #6a90b0; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }");
        m_vBar2->setProperty("active", false);
        m_vBar2->installEventFilter(this);
        m_scrollRow2->addWidget(m_vBar2);   // left of the column (left wall) by default
        m_scrollRow2->addWidget(m_scrollArea2, 1);
        if (auto* inner = m_scrollArea2->verticalScrollBar()) {
            const auto syncRange = [this, inner] {
                m_vBar2->setRange(inner->minimum(), inner->maximum());
                m_vBar2->setPageStep(inner->pageStep());
                m_vBar2->setSingleStep(inner->singleStep());
                m_vBar2->setEnabled(inner->maximum() > inner->minimum());
            };
            connect(inner, &QScrollBar::rangeChanged, m_vBar2, syncRange);
            connect(inner, &QScrollBar::valueChanged, m_vBar2, &QScrollBar::setValue);
            connect(m_vBar2, &QScrollBar::valueChanged, inner, &QScrollBar::setValue);
            syncRange();
        }
        auto* container2 = new FlexContainer;
        m_stack2 = new QVBoxLayout(container2);
        m_stack2->setSizeConstraint(QLayout::SetNoConstraint);
        m_stack2->setContentsMargins(0, 0, 0, kStackBottomMargin);
        m_stack2->setSpacing(0);
        m_stack2->addStretch(1);
        m_scrollArea2->setWidget(container2);
        m_scrollArea2->viewport()->installEventFilter(this);
        container2->installEventFilter(this);
        m_second->hide();
    }
    installDockDropHandlers();   // ANAN-100D port: drag to float / dock
    // Build 894: a tile docked back from its window returns to the slot it
    // left -- in two-panel mode that may be the other panel's; the rebuild
    // puts it in its own panel, in its place.
    if (m_containerMgr) {
        connect(m_containerMgr, &ContainerManager::containerDocked, this,
                [this](const QString&) {
            if (m_dualMode)
                rebuildStackOrder();
        });
    }

    auto& settings = AppSettings::instance();

    // Migrate Applet_DIGI → Applet_CAT on first run after the DIGI split (#1627).
    // DAX/TCI/IQ default off regardless — only the CAT tile inherits the old
    // DIGI visibility because the CAT button replaces DIGI's slot in the tray.
    if (settings.contains("Applet_DIGI") && !settings.contains("Applet_CAT")) {
        settings.setValue("Applet_CAT", settings.value("Applet_DIGI", "False").toString());
        settings.remove("Applet_DIGI");
        settings.save();
    }

    // ── Build all applets with title bars ────────────────────────────────────

    // Helper: create an applet entry with draggable title bar
    // Event filter to initiate drag from existing applet title bars (top 16px).
    // Installed on each wrapper widget.
    class DragFilter : public QObject {
    public:
        DragFilter(const QString& id, QWidget* parent) : QObject(parent), m_id(id) {}
    protected:
        bool eventFilter(QObject* obj, QEvent* ev) override {
            auto* w = qobject_cast<QWidget*>(obj);
            if (!w) return false;
            if (ev->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (me->button() == Qt::LeftButton && me->pos().y() < 18)
                    m_dragStart = me->pos();
            } else if (ev->type() == QEvent::MouseMove) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if ((me->buttons() & Qt::LeftButton) && !m_dragStart.isNull()
                    && (me->pos() - m_dragStart).manhattanLength() > 10) {
                    auto* drag = new QDrag(w);
                    auto* mimeData = new QMimeData;
                    mimeData->setData("application/x-aethersdr-applet", m_id.toUtf8());
                    drag->setMimeData(mimeData);
                    QPixmap pm(w->width(), 16);
                    pm.fill(Qt::transparent);
                    w->render(&pm, QPoint(), QRegion(0, 0, w->width(), 16));
                    drag->setPixmap(pm);
                    drag->setHotSpot(me->pos());
                    drag->exec(Qt::MoveAction);
                    m_dragStart = {};
                    return true;
                }
            } else if (ev->type() == QEvent::MouseButtonRelease) {
                m_dragStart = {};
            }
            return false;
        }
    private:
        QString m_id;
        QPoint m_dragStart;
    };

    // Post-Phase-4c: each applet lives inside a ContainerWidget with
    // its own ContainerTitleBar (drag handle + float + close buttons).
    // `contentOrContainer` may be either the raw applet widget (we
    // wrap it in a new leaf container) or an already-built
    // ContainerWidget (used by composite tiles like TXDSP whose
    // structure was built outside this helper) — qobject_cast picks
    // the right path.
    auto makeEntry = [&](const QString& id, const QString& label,
                         QWidget* contentOrContainer, bool defaultOn,
                         QWidget* rowParent, QLayout* rowLayout,
                         const QString& buttonText = QString()) -> AppletEntry {
        ContainerWidget* c =
            qobject_cast<ContainerWidget*>(contentOrContainer);
        if (!c) {
            c = m_containerMgr->createContainer(id, label);
            c->setContent(contentOrContainer);
        }

        QPushButton* btn = nullptr;
        // rowLayout != nullptr is the legacy "this applet has a bar button"
        // signal — we now register the button into m_barButtons and let
        // applyBarLayout() decide whether it lands in the favorites
        // row or the drawer.  The rowParent/rowLayout args themselves
        // are ignored (kept in the signature only to minimise churn at
        // the call sites).
        (void)rowParent;
        if (rowLayout) {
            const QString visible = buttonText.isEmpty() ? id : buttonText;
            btn = new QPushButton(visible, m_drawer);
            btn->setCheckable(true);
            registerBarButton(id, visible, label, btn, defaultOn);
        }

        const QString key = QStringLiteral("Applet_%1").arg(id);
        bool on = settings.value(key, defaultOn ? "True" : "False").toString() == "True";
        if (btn) btn->setChecked(on);
        c->setContainerVisible(on);

        // One-shot legacy-float migration: if the old
        // FloatingApplet_<ID>_IsFloating key says this applet was
        // floating before the container refactor, route it through
        // the container manager so the float state carries over.
        // The key is read once; the new ContainerManager persistence
        // takes over from that point.
        // Sanitize '/' in IDs like "P/CW" — System A's floatKey() helper
        // replaced '/' with '_', so match that exact key format here.
        QString safeId = id;
        safeId.replace('/', '_');
        const QString legacyFloatKey =
            QStringLiteral("FloatingApplet_%1_IsFloating").arg(safeId);
        if (settings.value(legacyFloatKey, "False").toString() == "True" && on) {
            QTimer::singleShot(0, this, [this, id, legacyFloatKey]() {
                if (!m_containerMgr) return;
                m_containerMgr->floatContainer(id);
                AppSettings::instance().remove(legacyFloatKey);
                AppSettings::instance().save();
            });
        }

        if (btn) {
            connect(btn, &QPushButton::toggled, this,
                    [this, c, key](bool checked) {
                // ANAN fork build 351 (operator, 13.11: "I floated the VUDU
                // panels; I close the windows and switch the button off, and
                // at every start they are there again"). Switching the
                // button off on a floating tile only HID its window: the
                // saved state stayed "floating, visible" and Applet_<id>
                // stayed True, so the next start floated and showed it
                // again. Off now does what the window's x does since build
                // 261: back to its panel slot, hidden, and saved.
                //
                // Build 756 (operator, 25.11: "a new rule for all applets -- if
                // the applet is pulled out, switching it off with the button
                // does not return it to the panel but only hides it; it comes
                // back by closing its window with the cross; not remembered,
                // works only within the session"): off on a floating tile
                // hides its window and marks it hidden for the session
                // (property kSessionHiddenProperty); on shows the window
                // again. Nothing of this is kept: ContainerManager::saveState
                // writes a session-hidden tile as in its panel slot and off,
                // so the next start has it there, off (build 351's fault --
                // a hidden floating window coming back -- stays fixed).
                if (c->isFloating() && !c->isPresentationManaged() && m_containerMgr) {
                    c->setProperty(ContainerManager::kSessionHiddenProperty,
                                   checked ? QVariant() : QVariant(true));
                    if (auto* w = c->window())
                        w->setVisible(checked);
                    AppSettings::instance().setValue(key, checked ? "True" : "False");
                    m_containerMgr->saveState();
                    return;
                }
                // Floating containers: raising = show the window,
                // lowering = hide it.  The manager owns the window
                // so we just toggle the container's visibility.
                if (c->isFloating()) {
                    if (c->isPresentationManaged()) {
                        c->setContainerVisible(checked);
                    }
                    if (auto* w = c->window())
                        w->setVisible(checked);
                    return;
                }
                c->setContainerVisible(checked);
                AppSettings::instance().setValue(key, checked ? "True" : "False");
            });
        }

        // Propagate visibility changes (e.g. driven by the close
        // button on the ContainerTitleBar) back to the tray toggle
        // and settings so everything stays in sync.
        connect(c, &ContainerWidget::visibilityChanged, this,
                [this, btn, key](bool visible) {
            if (btn) {
                QSignalBlocker b(btn);
                btn->setChecked(visible);
            }
            // Recall-driven changes are workspace state, not preference
            // changes (red-team B2) — the button sync above still runs so
            // the bar stays honest either way.
            if (!m_recallInProgress) {
                AppSettings::instance().setValue(key, visible ? "True" : "False");
            }
        });

        return {id, c, c->titleBar(), btn};
    };

    // Controls lock toggle — disables wheel/mouse on sidebar sliders (#745)
    {
        m_lockBtn = new QPushButton("LOCK", m_drawer);
        m_lockBtn->setCheckable(true);
        m_lockBtn->setToolTip("Lock sidebar controls — prevent accidental\n"
                              "value changes while scrolling");
        m_lockBtn->setAccessibleName("Lock controls");
        m_lockBtn->setAccessibleDescription("Lock sidebar controls to prevent accidental value changes");
        // LCK is session-only: start every app launch unlocked and do not
        // restore or persist the prior session's state.
        AppSettings::instance().remove("ControlsLocked");
        m_lockBtn->setChecked(false);
        ControlsLock::setLocked(false);
        // ID stays "LCK" so saved layouts from earlier builds still match.
        registerBarButton("LCK", "LOCK", "Lock sidebar controls", m_lockBtn);
        connect(m_lockBtn, &QPushButton::toggled, this, [this](bool on) {
            setControlsLocked(on);
        });
    }

    // VU button — toggles the S-Meter container (not in the
    // reorderable stack; sits permanently at the top of the sidebar).
    {
        m_vuBtn = new QPushButton("VU", m_drawer);
        m_vuBtn->setCheckable(true);
        m_vuBtn->setChecked(sMeterOn);
        registerBarButton("VU", "VU", "S-Meter", m_vuBtn);

        connect(m_vuBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_sMeterContainer) return;
            // When floating, toggle the floating window visibility
            // instead of the (empty) panel slot.
            // Build 352: off on a floating S-Meter was only a hidden window,
            // nothing saved -- it came back floating at the next start (the
            // same fault as the other tiles, build 351). Off = back to its
            // place, hidden, saved.
            // Build 756: the same rule as the other tiles -- off hides the
            // floating window for the session, on shows it; the × docks it.
            if (m_sMeterContainer->isFloating()
                && !m_sMeterContainer->isPresentationManaged() && m_containerMgr) {
                m_sMeterContainer->setProperty(ContainerManager::kSessionHiddenProperty,
                                               on ? QVariant() : QVariant(true));
                if (auto* w = m_sMeterContainer->window())
                    w->setVisible(on);
                AppSettings::instance().setValue("Applet_VU", on ? "True" : "False");
                m_containerMgr->saveState();
                return;
            }
            if (m_sMeterContainer->isFloating()) {
                if (auto* w = m_sMeterContainer->window())
                    w->setVisible(on);
                return;
            }
            m_sMeterContainer->setContainerVisible(on);
            AppSettings::instance().setValue(
                "Applet_VU", on ? "True" : "False");
        });

        // Keep the button in sync with close-button / external
        // visibility changes.
        connect(m_sMeterContainer, &ContainerWidget::visibilityChanged,
                this, [this](bool visible) {
            if (m_vuBtn) {
                QSignalBlocker b(m_vuBtn);
                m_vuBtn->setChecked(visible);
            }
            AppSettings::instance().setValue(
                "Applet_VU", visible ? "True" : "False");
            syncMicMeterDuplicates();   // build 758
        });
        // Build 758: the Mic applet's COMP / ALC gauges follow the meter's
        // visibility (after the handler above has acted on the button).
        connect(m_vuBtn, &QPushButton::toggled, this, [this](bool) {
            syncMicMeterDuplicates();
        });

        // Legacy float-state migration: if the user had the S-Meter
        // popped out under the old FloatingAppletWindow path, carry
        // that over to the container system on first launch.
        if (sMeterOn && settings.value(
                "FloatingApplet_VU_IsFloating", "False").toString() == "True") {
            QTimer::singleShot(0, this, [this]() {
                if (!m_containerMgr) return;
                m_containerMgr->floatContainer("VU");
                AppSettings::instance().remove("FloatingApplet_VU_IsFloating");
                AppSettings::instance().save();
            });
        }
    }

    // Create all applets — row 1: core, row 2: accessories/conditional.
    // PWR is independent from the fixed VU container and participates in the
    // normal order/float/visibility system. Keep it first so enabling it places
    // it directly below the S-meter, but leave it off until the user opts in.
    // Its bar button remains visible through defaultButtonOrder().
    m_crossNeedleApplet = new CrossNeedleMeterApplet;
    {
        AppletEntry powerEntry = makeEntry("PWR", "Power & SWR",
                                           m_crossNeedleApplet, false,
                                           m_drawer, m_drawerLayout);
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(powerEntry.widget)) {
            // 640x427 meter face plus the container's fixed 18px title bar.
            // Saved geometry takes over after the user resizes it.
            container->setDefaultFloatingSize(QSize(640, 445));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_crossNeedleApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas = floating presentation (see the VU
                        // handler above).
                        m_crossNeedleApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(powerEntry);
    }

    m_rxApplet = new RxApplet;
    m_appletOrder.append(makeEntry("RX", "RX Controls", m_rxApplet, true, m_drawer, m_drawerLayout));

    // A cohesive broadcast receiver tile follows the selected slice. The
    // container owns docking, floating, layout and the operator's open/closed
    // choice; temporary mode/capability loss must not overwrite that choice.
    m_wfmApplet = new WfmApplet;
    m_appletOrder.append(makeEntry("WFM", "WFM", m_wfmApplet, true,
                                   m_drawer, m_drawerLayout));
    markHardwareConditional("WFM");
    connect(m_wfmApplet, &WfmApplet::availabilityChanged,
            this, &AppletPanel::setWfmAvailable);

    // Tuner / Amp entries use makeEntry like everything else;
    // MainWindow toggles tray-button visibility via setTunerVisible /
    // setAmpVisible once the hardware reports its presence.  Until
    // then the tray button stays hidden and the container itself
    // starts hidden (defaultOn = false).
    m_tunerApplet = new TunerApplet;
    {
        auto entry = makeEntry("TUN", "TGXL", m_tunerApplet, false,
                               m_drawer, m_drawerLayout);
        m_tuneBtn = entry.btn;
        markHardwareConditional("TUN");
        // Popped out or on the canvas, the applet switches to the tuner's
        // own front-panel layout — port strips, relay dials and discrete
        // keys — same pattern as PWR and SPE above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // The expanded layout asks for 361x242; this rounds that up to a
            // comfortable strip — wide enough that the source and frequency
            // on a port row are never the thing that gets elided. Saved user
            // geometry takes over after the first resize.
            container->setDefaultFloatingSize(QSize(520, 275));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_tunerApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas is a floating presentation too (see PWR).
                        m_tunerApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    m_ampApplet = new AmpApplet;
    {
        auto entry = makeEntry("AMP", "PGXL", m_ampApplet, false,
                               m_drawer, m_drawerLayout);
        m_ampBtn = entry.btn;
        markHardwareConditional("AMP");
        // Popped out or on the canvas, the applet switches to the amplifier's
        // own front-panel layout — port strips and a discrete standby key —
        // same pattern as TUN above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // Wide enough that a port strip's source name is never the thing
            // that gets elided. Saved user geometry takes over after the first
            // resize.
            container->setDefaultFloatingSize(QSize(540, 380));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_ampApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas is a floating presentation too (see PWR).
                        m_ampApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    // ACOM S-series amplifier — independent of AMP (PGXL): a station can
    // have both a radio-relayed PGXL and a direct-connected ACOM amplifier
    // at once. See docs/architecture/acom-600s-amplifier-design.md.
    m_acomApplet = new AcomApplet;
    {
        auto entry = makeEntry("ACOM", "ACOM Amplifier", m_acomApplet, false,
                               m_drawer, m_drawerLayout);
        m_acomBtn = entry.btn;
        markHardwareConditional("ACOM");
        m_appletOrder.append(entry);
    }

    // SPE Expert amplifier — independent of AMP (PGXL) and ACOM for the same
    // multi-amplifier-station reason. See
    // docs/architecture/spe-expert-amplifier-design.md.
    m_speApplet = new SpeApplet;
    {
        auto entry = makeEntry("SPE", "SPE Expert Amplifier", m_speApplet, false,
                               m_drawer, m_drawerLayout);
        m_speBtn = entry.btn;
        markHardwareConditional("SPE");
        // Popped out, the applet switches to its roomier presentation and
        // reveals the FRONT PANEL key group (SpeApplet::setFloating) — same
        // pattern as the PWR cross-needle above.
        if (ContainerWidget* container =
                qobject_cast<ContainerWidget*>(entry.widget)) {
            // Wide enough for the LCD mirror's 2x glass (480px + bezel).
            container->setDefaultFloatingSize(QSize(540, 760));
            connect(container, &ContainerWidget::dockModeChanged,
                    m_speApplet,
                    [this](ContainerWidget::DockMode mode) {
                        m_speApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
        m_appletOrder.append(entry);
    }

    // VK3AMP amplifier — independent of both AMP (PGXL) and ACOM: a station
    // can have a radio-relayed PGXL, a direct ACOM, and a direct VK3AMP all
    // present at once, each fully independent hardware. See
    // docs/architecture/vkamp-amplifier-design.md.
    m_vkampApplet = new VkampApplet;
    {
        auto entry = makeEntry("VKAMP", "VK3AMP Amplifier", m_vkampApplet, false,
                               m_drawer, m_drawerLayout);
        m_vkampBtn = entry.btn;
        markHardwareConditional("VKAMP");
        m_appletOrder.append(entry);
    }

    // Elecraft KPA500 serial/raw-TCP amplifier, independent
    // of every other amplifier applet. See
    // docs/architecture/elecraft-kpa500-kat500-design.md.
    m_kpa500Applet = new Kpa500Applet;
    {
        auto entry = makeEntry("KPA500", "Elecraft KPA500 Amplifier", m_kpa500Applet,
                               false, m_drawer, m_drawerLayout, "KP500");
        m_kpa500Btn = entry.btn;
        m_kpa500Btn->setObjectName(QStringLiteral("kpa500BarButton"));
        m_kpa500Btn->setAccessibleName(tr("Elecraft KPA500 amplifier"));
        markHardwareConditional("KPA500");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kpa500Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kpa500Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    m_kat500Applet = new Kat500Applet;
    {
        auto entry = makeEntry("KAT500", "Elecraft KAT500 Tuner", m_kat500Applet,
                               false, m_drawer, m_drawerLayout, "KT500");
        entry.btn->setObjectName(QStringLiteral("kat500BarButton"));
        entry.btn->setAccessibleName(tr("Elecraft KAT500 tuner"));
        markHardwareConditional("KAT500");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kat500Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kat500Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    m_kxpa100Applet = new Kxpa100Applet;
    {
        auto entry = makeEntry("KXPA100", "Elecraft KXPA100 Amplifier / Tuner", m_kxpa100Applet,
                               false, m_drawer, m_drawerLayout, "KX100");
        entry.btn->setObjectName(QStringLiteral("kxpa100BarButton"));
        entry.btn->setAccessibleName(tr("Elecraft KXPA100 amplifier and tuner"));
        markHardwareConditional("KXPA100");
        if (auto* container = qobject_cast<ContainerWidget*>(entry.widget)) {
            container->setDefaultFloatingSize(QSize(560, 720));
            connect(container, &ContainerWidget::dockModeChanged, m_kxpa100Applet,
                    [this](ContainerWidget::DockMode mode) {
                m_kxpa100Applet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
            });
        }
        m_appletOrder.append(entry);
    }

    // Elecraft KPA1500 — independent of AMP (PGXL), ACOM, SPE and VKAMP
    // for the same reason they are independent of each other: a station can
    // have any combination of them connected at once. Deliberately NOT in
    // kDefaultOrder: the KPA1500 has no discovery path, so the stored
    // Peripherals configuration is the only thing that can ever reveal it.
    // See docs/architecture/kpa1500-amplifier-design.md.
    m_kpa1500Applet = new Kpa1500Applet;
    {
        auto entry = makeEntry("KPA1500", "Elecraft KPA1500", m_kpa1500Applet, false,
                               m_drawer, m_drawerLayout);
        m_kpa1500Btn = entry.btn;
        markHardwareConditional("KPA1500");
        m_appletOrder.append(entry);
    }

    // RF-KIT amplifier — independent of every other amplifier applet for the
    // same reason the KPA1500 is: a station can have any combination of them
    // connected at once. Deliberately NOT in kDefaultOrder either: the RF-KIT
    // has no discovery path, so the stored Peripherals configuration is the
    // only thing that can ever reveal it. See
    // docs/architecture/rfkit-amplifier-design.md.
    m_rfkitApplet = new RfkitApplet;
    {
        auto entry = makeEntry("RFKIT", "RF-KIT Amplifier", m_rfkitApplet, false,
                               m_drawer, m_drawerLayout);
        m_rfkitBtn = entry.btn;
        markHardwareConditional("RFKIT");
        m_appletOrder.append(entry);
    }

    // LP-100A wattmeter — an instrument rather than an amplifier, so it is
    // independent of every amplifier applet above and lives in the Metering
    // category. Deliberately NOT in kDefaultOrder: it has no discovery path,
    // so the stored Peripherals configuration is the only thing that can ever
    // reveal it. See docs/architecture/lp-100a-wattmeter-design.md.
    m_lpMeterApplet = new LpMeterApplet;
    {
        auto entry = makeEntry("LP100", "LP-100A Meter", m_lpMeterApplet, false,
                               m_drawer, m_drawerLayout);
        markHardwareConditional("LP100");
        m_appletOrder.append(entry);
    }

    m_txApplet = new TxApplet;
    m_appletOrder.append(makeEntry("TX", "TX Controls", m_txApplet, true, m_drawer, m_drawerLayout));

    m_phoneCwApplet = new PhoneCwApplet;
    m_appletOrder.append(makeEntry("P/CW", "Mic", m_phoneCwApplet, true, m_drawer, m_drawerLayout, "Mic"));
    syncMicMeterDuplicates();   // build 758

    m_eqApplet = new EqApplet;
    m_appletOrder.append(makeEntry("EQ", "Equalizer", m_eqApplet, true, m_drawer, m_drawerLayout));

    m_waveApplet = new WaveApplet;
    m_appletOrder.append(makeEntry("WAVE", "Waveform", m_waveApplet, true, m_drawer, m_drawerLayout, "WAV"));

    // Mini-Pan — the K4-style narrow scope. Deliberately an applet and NOT a
    // View-menu item: the menu bar does not exist in Minimal Mode, which is
    // exactly when the operator wants this. The tray button below is the only
    // entry point reachable there. Off by default because it is a specialist
    // view, not because it is expensive — it creates nothing on the radio, it
    // just re-slices the main pan's frames. Float it out via the container
    // title bar to keep it over a logging app.
    m_miniPanApplet = new MiniPanApplet;
    m_appletOrder.append(makeEntry("MPAN", "Mini-Pan", m_miniPanApplet, false, m_drawer, m_drawerLayout, "MINI"));

    // CEQ and CMP have no tray toggle; their visibility follows DSP bypass state
    // from the CHAIN widget and floating editors. The TX DSP applets live in one
    // "tx_dsp" container (#1713) whose titlebar is hidden (the AppletEntry wrapper
    // supplies drag handle and toggle); each applet is a sub-container with its own
    // float/close. CEQ has separate Tx- and Rx-bound instances.
    m_clientEqTxApplet  = new ClientEqApplet(ClientEqApplet::Path::Tx);
    m_clientEqRxApplet  = new ClientEqApplet(ClientEqApplet::Path::Rx);
    m_clientCompApplet   = new ClientCompApplet(ClientCompApplet::Side::Tx);
    m_clientCompRxApplet = new ClientCompApplet(ClientCompApplet::Side::Rx);
    m_clientGateApplet   = new ClientGateApplet(ClientGateApplet::Side::Tx);
    m_clientGateRxApplet = new ClientGateApplet(ClientGateApplet::Side::Rx);
    m_clientDeEssApplet = new ClientDeEssApplet;
    m_clientTubeApplet   = new ClientTubeApplet(ClientTubeApplet::Side::Tx);
    m_clientTubeRxApplet = new ClientTubeApplet(ClientTubeApplet::Side::Rx);
    m_clientPuduApplet   = new ClientPuduApplet(ClientPuduApplet::Side::Tx);
    m_clientPuduRxApplet = new ClientPuduApplet(ClientPuduApplet::Side::Rx);
    m_clientReverbApplet = new ClientReverbApplet;
    m_clientRxDspApplet  = new ClientRxDspApplet;
    m_clientChainApplet = new ClientChainApplet;

    auto* txDsp = m_containerMgr->createContainer(
        "tx_dsp", QString::fromUtf8("Aetherial Audio\xe2\x84\xa2"));
    // Cap the column width so popped-out floating windows don't grow
    // wider than the chain visualisation needs.  Docked columns are
    // already narrower so this is a no-op there.
    if (txDsp) txDsp->setMaximumWidth(280);

    auto makeChildContainer = [this](const QString& id,
                                     const QString& title,
                                     QWidget* applet,
                                     int index) {
        auto* child = m_containerMgr->createContainer(
            id, title, /*contentType=*/{}, /*parentId=*/"tx_dsp", index);
        if (child) child->setContent(applet);
        return child;
    };
    // CHAIN lives directly inside the TX DSP container body — no
    // sub-titlebar, no independent pop-out.  Floating the TX DSP
    // parent carries CHAIN along with it.  (CEQ and CMP remain as
    // pop-outable sub-containers since users commonly want them
    // floating while working on the chain.)
    if (txDsp) txDsp->insertChildWidget(-1, m_clientChainApplet);
    makeChildContainer("gate",    "Aetherial TX Gate",       m_clientGateApplet,   -1);
    makeChildContainer("gate-rx", "Aetherial AGC-G",          m_clientGateRxApplet, -1);
    makeChildContainer("ceq",     "Aetherial TX EQ",          m_clientEqTxApplet,   -1);
    makeChildContainer("ceq-rx",  "Aetherial RX EQ",          m_clientEqRxApplet,   -1);
    makeChildContainer("dess",    "Aetherial De-Esser",       m_clientDeEssApplet,  -1);
    makeChildContainer("cmp",     "Aetherial Compressor",     m_clientCompApplet,   -1);
    makeChildContainer("cmp-rx",  "Aetherial AGC-C",          m_clientCompRxApplet, -1);
    makeChildContainer("tube",    "Aetherial Mic-PreAmp",     m_clientTubeApplet,   -1);
    makeChildContainer("tube-rx", "Aetherial Dynamic Tube",   m_clientTubeRxApplet, -1);
    makeChildContainer("pudu",    QStringLiteral("Aetherial TX Voice Processor"), m_clientPuduApplet,   -1);
    makeChildContainer("pudu-rx", QString::fromUtf8("Aetherial RX Poodoo\xe2\x84\xa2"), m_clientPuduRxApplet, -1);
    makeChildContainer("reverb",  "Aetherial FreeVerb",       m_clientReverbApplet, -1);
    makeChildContainer("dsp-rx",  "Aetherial Noise Reduction", m_clientRxDspApplet, -1);

    // One-shot settings migration (#1713 Phase 4b): carry over the
    // legacy Applet_CHAIN visibility to the new Applet_TXDSP key so
    // existing users who had the chain tile showing don't have to
    // re-enable it.  Run once — only fills TXDSP when it's absent.
    if (!settings.contains("Applet_TXDSP")
        && settings.contains("Applet_CHAIN")) {
        settings.setValue(
            "Applet_TXDSP",
            settings.value("Applet_CHAIN", "False").toString());
    }

    // Register the composite tx_dsp container as one tile in the
    // applet tray — users toggle it, drag it, and pop it out as a
    // unit.  Individual section pop-outs happen via each sub-
    // container's own titlebar inside.  Button label is "VUDU" —
    // marketing name for the whole TX-DSP composite.  Settings ID
    // stays TXDSP for persistence.
    {
        auto entry = makeEntry("TXDSP", QString::fromUtf8("Aetherial Audio\xe2\x84\xa2"),
                               txDsp, false, m_drawer, m_drawerLayout, "VUDU");
        // Make the composite's drag MIME match its owning AppletEntry.id
        // so the drop handler's fast lookup hits directly.  Container
        // persistence keys still use the internal id ("tx_dsp") — drag
        // identity and container identity are deliberately separate
        // concepts here. (#3057, supersedes #1836 dropEvent fallback)
        if (txDsp) txDsp->setDragId("TXDSP");
        m_appletOrder.append(entry);
    }

    m_catControlApplet = new CatControlApplet;
    {
        auto catEntry = makeEntry("CAT", "CAT Control", m_catControlApplet, false, m_drawer, m_drawerLayout);
        m_appletOrder.append(catEntry);
        // Switch the applet between its simple (docked) and full-table (floating) views.
        if (auto* c = qobject_cast<ContainerWidget*>(catEntry.widget)) {
            connect(c, &ContainerWidget::dockModeChanged, m_catControlApplet,
                    [this](ContainerWidget::DockMode mode) {
                        // Canvas = the full-table floating view (see the
                        // VU handler above): the operator sized the rect,
                        // so the simple rail page wastes it.
                        m_catControlApplet->setFloating(
                            mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
    }

    m_daxApplet = new DaxApplet;
    m_appletOrder.append(makeEntry("DAX", "DAX Audio", m_daxApplet, false, m_drawer, m_drawerLayout));

    m_tciApplet = new TciApplet;
    m_appletOrder.append(makeEntry("TCI", "TCI Server", m_tciApplet, false, m_drawer, m_drawerLayout));

    m_daxIqApplet = new DaxIqApplet;
    m_appletOrder.append(makeEntry("IQ", "DAX IQ", m_daxIqApplet, false, m_drawer, m_drawerLayout));

    // ANAN port (operator, 09.11): the DRM receiver. Docked: state, services
    // and text; popped out: slideshow, Journaline and the receiver settings.
    m_drmApplet = new DrmApplet;
    {
        auto drmEntry = makeEntry("DRM", "DRM Receiver", m_drmApplet, false, m_drawer, m_drawerLayout);
        m_appletOrder.append(drmEntry);
        if (auto* c = qobject_cast<ContainerWidget*>(drmEntry.widget)) {
            connect(c, &ContainerWidget::dockModeChanged, m_drmApplet,
                    [this](ContainerWidget::DockMode mode) {
                        m_drmApplet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
    }

    m_profApplet = new ProfileSwitcherApplet;
    m_appletOrder.append(makeEntry("PROF", "Profile Switcher", m_profApplet, false, m_drawer, m_drawerLayout));

#ifdef HAVE_RADE
    m_radeApplet = new RadeApplet;
    m_appletOrder.append(makeEntry("RADE", "FDV (FreeDV)", m_radeApplet, false, m_drawer, m_drawerLayout, "FDV"));
#endif

    m_agApplet = new AntennaGeniusApplet;
    {
        auto entry = makeEntry("AG", "Antenna Genius", m_agApplet, false,
                               m_drawer, m_drawerLayout);
        m_agBtn = entry.btn;
        markHardwareConditional("AG");
        m_appletOrder.append(entry);
    }

    // ShackSwitch applet — shown instead of/alongside AG for ShackSwitch devices.
    // Button starts hidden (mirroring AG) and is shown only when a ShackSwitch
    // is actually connected or discovered, so a fresh install with no SS
    // configured does not display a stray SS button in the top right.
    m_ssApplet = new ShackSwitchApplet;
    {
        auto entry = makeEntry("SS", "ShackSwitch", m_ssApplet, false, m_drawer, m_drawerLayout);
        m_ssBtn = entry.btn;
        markHardwareConditional("SS");
        m_appletOrder.append(entry);
    }

    // ANAN fork build 858 (operator, 27.11): the band selection applet on
    // the Green Heron (GHE) applet's button -- GHE is gone from the bar (an
    // Everyware antenna switch server has no part in this fork's radios).
    // Saved layouts move GHE's place to it (loadButtonLayout, AppletOrder).
    m_bandApplet = new BandApplet;
    m_appletOrder.append(makeEntry("BAND", "Bands", m_bandApplet, false, m_drawer, m_drawerLayout));

    // ANAN fork build 1218 (operator, 30.12: PSTRotator for a user, Hamlib's
    // rotctld too; "its button switched on by a check box in Appearance"):
    // the ROT applet. Its button is hardware-conditional, shown by
    // setRotatorVisible() from View > Appearance > Title Bar (build 1219).
    m_rotApplet = new RotatorApplet;
    m_appletOrder.append(makeEntry("ROT", "Rotator", m_rotApplet, false, m_drawer, m_drawerLayout));
    markHardwareConditional("ROT");
    QTimer::singleShot(0, this, [this] {
        setRotatorVisible(AppSettings::instance()
                              .value(QStringLiteral("RotatorAppletEnabled"), QStringLiteral("False"))
                              .toString() == QStringLiteral("True"));
    });

    // ANAN fork build 864: the detached-flag applets (View > Appearance >
    // Extra Applets > Detach Flag to Applet), one per receiver 0 .. 5, no bar
    // button: opened by that button, closed for good by their x.
    for (int i = 0; i < kDetachedFlagCount; ++i) {
        const QString id = QStringLiteral("FLAG%1").arg(i);
        m_detachedFlags[i] = new DetachedFlagApplet(i);
        const QString title = QStringLiteral("Flag %1").arg(QChar(QLatin1Char('A').unicode() + i));
        AppletEntry e = makeEntry(id, title, m_detachedFlags[i], false, nullptr, nullptr);
        m_containerMgr->setCloseHides(id);
        // Build 869: its floating window is always exactly its size.
        if (auto* fc = qobject_cast<ContainerWidget*>(e.widget))
            fc->setProperty("aetherFitContentExactly", true);
        connect(qobject_cast<ContainerWidget*>(e.widget), &ContainerWidget::visibilityChanged, this, [this, i](bool visible) {
            if (!visible && !m_recallInProgress)
                emit detachedFlagClosed(i);
        });
        m_appletOrder.append(e);
    }

    // ANAN fork build 868: Extra Band Applet / Extra Mode Applet (View >
    // Appearance > Extra Applets), the bottom panel's HAM Bands and Modes
    // buttons as applets; no bar button, opened from there, closed by their x.
    // MainWindow gives the buttons their bands / modes.
    m_extraBand = new ExtraButtonsApplet(QStringLiteral("extraBandApplet"), 2, 6, 24.0 / 15.0);
    m_appletOrder.append(makeEntry("XBAND", "Extra Bands", m_extraBand, false, nullptr, nullptr));
    m_containerMgr->setCloseHides(QStringLiteral("XBAND"));
    m_extraMode = new ExtraButtonsApplet(QStringLiteral("extraModeApplet"), 2, 4, 30.0 / 15.0);
    m_appletOrder.append(makeEntry("XMODE", "Extra Modes", m_extraMode, false, nullptr, nullptr));
    m_containerMgr->setCloseHides(QStringLiteral("XMODE"));
    // ANAN fork build 900: the Odyssey-3 firmware updater (View > Appearance
    // > Extra Applets > Odyssey-3 FW Updater), no bar button, closed by its x.
    m_odysseyFw = new OdysseyFwUpdaterApplet;
    m_appletOrder.append(makeEntry("ODYFW", "Odyssey-3 FW Updater", m_odysseyFw, false, nullptr, nullptr));
    m_containerMgr->setCloseHides(QStringLiteral("ODYFW"));

#ifdef HAVE_MQTT
    m_mqttApplet = new MqttApplet;
    m_appletOrder.append(makeEntry("MQTT", "MQTT", m_mqttApplet, false, m_drawer, m_drawerLayout));
#endif
    // ANAN-100D port: CW tile, in MQTT's place (empty for now).
    m_cwApplet = new CwApplet;
    m_appletOrder.append(makeEntry("CW", "CW", m_cwApplet, false, m_drawer, m_drawerLayout));
    // ANAN-100D port: PureSignal tile.
    m_psApplet = new PsApplet;
    m_appletOrder.append(makeEntry("PS", "PureSignal", m_psApplet, false, m_drawer, m_drawerLayout, "PS"));
    // ANAN fork build 1184 (operator, 28.12): diversity -- docked the main
    // controls, popped out also the settings, graphs and readings.
    m_divApplet = new DivApplet;
    {
        auto divEntry = makeEntry("DIV", "Diversity", m_divApplet, false, m_drawer, m_drawerLayout, "DIV");   // build 1211: "DIV", operator
        m_appletOrder.append(divEntry);
        if (auto* c = qobject_cast<ContainerWidget*>(divEntry.widget)) {
            connect(c, &ContainerWidget::dockModeChanged, m_divApplet,
                    [this](ContainerWidget::DockMode mode) {
                        m_divApplet->setFloating(mode != ContainerWidget::DockMode::PanelDocked);
                    });
        }
    }

    // ANAN fork build 1230 (operator, 31.12): FM -- the CTCSS tone squelch and
    // tone, the repeater offset, the 1750 Hz call tone.
    m_fmApplet = new FmApplet;
    m_appletOrder.append(makeEntry("FM", "FM Repeater", m_fmApplet, false, m_drawer, m_drawerLayout, "FM"));
    // Build 1234 (operator, 31.12: "switching the FM button off in
    // Appearance, as ROT"): hardware-conditional, shown by setFmVisible()
    // from View > Appearance > Title Bar > FM Applet (on by default).
    markHardwareConditional("FM");
    QTimer::singleShot(0, this, [this] {
        setFmVisible(AppSettings::instance()
                         .value(QStringLiteral("FmAppletEnabled"), QStringLiteral("True"))
                         .toString() == QStringLiteral("True"));
    });

    // ANAN fork build 1240 (operator, 02.01): REC -- ten voice slots recorded
    // from the transmit audio and played on the air; switched by View >
    // Appearance > Title Bar > REC Applet (on by default).
    m_recApplet = new RecApplet;
    // Build 1241 (operator, 02.01): the applet is titled "Recorder", REC is its button.
    m_appletOrder.append(makeEntry("REC", "Recorder", m_recApplet, false, m_drawer, m_drawerLayout, "REC"));
    markHardwareConditional("REC");
    QTimer::singleShot(0, this, [this] {
        setRecVisible(AppSettings::instance()
                          .value(QStringLiteral("RecAppletEnabled"), QStringLiteral("True"))
                          .toString() == QStringLiteral("True"));
    });

    // Place the drawer toggle into the favorites row, then apply the
    // saved (or default) favorites layout to populate both strips.
    loadButtonLayout();
    setWfmAvailable(m_wfmApplet->isAvailable());
    // ANAN fork build 1187: the DRM button only with View > Appearance >
    // Show DRM Button (AppSettings ShowDrmButton, default off).
    setDrmButtonShown(AppSettings::instance()
                          .value(QStringLiteral("ShowDrmButton"), QStringLiteral("False"))
                          .toString() == QLatin1String("True"));
    applyBarLayout();

    // Restore drawer open/closed state (default closed).  Signals blocked
    // to skip the AppSettings::save() roundtrip during init.
    const bool drawerOpen =
        AppSettings::instance().value("ButtonBarDrawerOpen", "False").toString() == "True";
    {
        QSignalBlocker b(m_drawerToggleBtn);
        m_drawerToggleBtn->setChecked(drawerOpen);
    }
    m_drawer->setVisible(drawerOpen);
    m_drawerToggleBtn->setText(drawerOpen
        ? QString::fromUtf8("\xe2\x96\xb2")
        : QString::fromUtf8("\xe2\x96\xbc"));

    // ── Restore saved order ─────────────────────────────────────────────────
    QString savedOrder = settings.value("AppletOrder").toString();
    if (!savedOrder.isEmpty()) {
        QStringList ids = savedOrder.split(',');
        // Build 858: the band applet takes GHE's place.
        for (QString& id : ids)
            if (id == QLatin1String("GHE") && !ids.contains(QStringLiteral("BAND")))
                id = QStringLiteral("BAND");
        QVector<AppletEntry> reordered;
        for (const auto& id : ids) {
            for (int i = 0; i < m_appletOrder.size(); ++i) {
                if (m_appletOrder[i].id == id) {
                    reordered.append(m_appletOrder[i]);
                    m_appletOrder.remove(i);
                    break;
                }
            }
        }

        // One-shot migration for saved layouts from before WAVE existed:
        // place WAVE immediately after EQ instead of letting the generic
        // "new applets" append path put it at the very end.
        bool migratedWaveOrder = false;
        if (ids.contains("EQ") && !ids.contains("WAVE")) {
            int waveIdx = -1;
            for (int i = 0; i < m_appletOrder.size(); ++i) {
                if (m_appletOrder[i].id == "WAVE") {
                    waveIdx = i;
                    break;
                }
            }
            if (waveIdx >= 0) {
                const AppletEntry waveEntry = m_appletOrder[waveIdx];
                m_appletOrder.remove(waveIdx);
                for (int i = 0; i < reordered.size(); ++i) {
                    if (reordered[i].id == "EQ") {
                        reordered.insert(i + 1, waveEntry);
                        migratedWaveOrder = true;
                        break;
                    }
                }
            }
        }

        // Append any remaining (new applets not in saved order)
        reordered.append(m_appletOrder);
        m_appletOrder = reordered;
        if (migratedWaveOrder)
            saveOrder();
    }

    rebuildStackOrder();

    // Float-state restore for individual applets happens per-entry in
    // makeEntry via the legacy FloatingApplet_<id>_IsFloating migration;
    // no separate loop needed.
}

CrossNeedleMeterWidget* AppletPanel::crossNeedleMeterWidget() const
{
    return m_crossNeedleApplet ? m_crossNeedleApplet->meterWidget() : nullptr;
}

void AppletPanel::setMeterTxValues(float forwardWatts, float swr)
{
    setStandardMeterTxValues(forwardWatts, swr);
    m_crossNeedleApplet->setTxMeters(forwardWatts, swr);
}

void AppletPanel::setStandardMeterTxValues(float forwardWatts, float swr)
{
    m_sMeter->setTxMeters(forwardWatts, swr);
    if (m_ananMm)
        m_ananMm->setTxMeters(forwardWatts, swr);   // build 680
}

void AppletPanel::setStandardRadioMeterTxValues(
    float forwardWatts, float forwardWattsInstant, float swr)
{
    m_sMeter->setRadioTxMeters(forwardWatts, forwardWattsInstant, swr);
    if (m_ananMm)
        m_ananMm->setTxMeters(forwardWatts, swr);   // build 680
}

void AppletPanel::setCrossNeedleDirectionalValues(
    float forwardWatts, float reflectedWatts, float swr,
    bool reflectedPowerMeasured)
{
    if (reflectedPowerMeasured) {
        m_crossNeedleApplet->setTxPowers(forwardWatts, reflectedWatts);
    } else {
        m_crossNeedleApplet->setTxMeters(forwardWatts, swr);
    }
}

void AppletPanel::setMeterTransmitting(bool transmitting)
{
    m_sMeter->setTransmitting(transmitting);
    if (m_ananMm)
        m_ananMm->setTransmitting(transmitting);   // build 680
    m_crossNeedleApplet->setTransmitting(transmitting);
}

void AppletPanel::setMeterPowerScale(int maxWatts, bool amplifierActive)
{
    m_sMeter->setPowerScale(maxWatts, amplifierActive);
    m_crossNeedleApplet->setPowerScale(maxWatts, amplifierActive);
}

void AppletPanel::persistVuMeterSettings() const
{
    MeterSettings::Snapshot settings;
    settings.txSelect = m_vuTxSelect;
    settings.rxSelect = m_vuRxSelect;
    settings.peakHoldEnabled = m_vuPeakHoldEnabled;
    settings.peakDecayRate = m_vuPeakDecayRate;
    settings.faceTheme = m_vuFaceTheme;

    AppSettings& appSettings = AppSettings::instance();
    appSettings.setValue(MeterSettings::kSettingsKey,
                         MeterSettings::encode(settings));
    appSettings.save();
}

void AppletPanel::applyMeterStyle()
{
    // Build 680: one of the two faces in the S-meter's place.
    if (!m_ananMm)
        return;
    m_sMeter->setVisible(!m_ananMmShown);
    m_ananMm->setVisible(m_ananMmShown);
    syncMicMeterDuplicates();   // build 758
}

// ANAN fork build 758 (operator, 26.11: "the Mic applet's Compression and
// ALC just copy the multi meter -- while the multi meter is up, hide them and
// let the applet's window scale to suit"): the multi meter is up when it is
// the chosen face and its S-meter tile is on (the VU button: docked, or a
// floating window not hidden). Not saved; follows the two settings.
void AppletPanel::syncMicMeterDuplicates()
{
    if (!m_phoneCwApplet)
        return;
    const bool meterUp = m_vuBtn && m_vuBtn->isChecked();
    const bool mmUp = m_ananMm && m_ananMmShown && meterUp;
    // Build 898 (operator, 29.11): the S-meter face repeats the TX applet's
    // gauges too -- the standard one both RF Pwr and SWR, the Icom vintage
    // one only the power. ANAN only (m_ananMm), as the option itself.
    const bool sUp = m_ananMm && !m_ananMmShown && meterUp && m_sMeter;
    // Build 766 (operator, 26.11): the multi meter's right-click option
    // "Hide duplicate gauges" (setting AnanMmHideDuplicates, on by default)
    // -- off, the applets keep all their gauges. With it: the Mic applet's
    // Compression, ALC Gain and ALC, the TX applet's RF Pwr and SWR.
    const bool hide = mmUp && AppSettings::instance()
        .value(QStringLiteral("AnanMmHideDuplicates"), QStringLiteral("True")).toString()
        == QLatin1String("True");
    m_phoneCwApplet->setMultiMeterShown(hide);
    const bool hideOn = AppSettings::instance()
        .value(QStringLiteral("AnanMmHideDuplicates"), QStringLiteral("True")).toString()
        == QLatin1String("True");
    if (m_txApplet) {
        const bool hidePower = hideOn && (mmUp || sUp);
        const bool hideSwr = hideOn && (mmUp || (sUp && !vintageMeter()));
        m_txApplet->setDuplicateGauges(hidePower, hideSwr);
    }
}

void AppletPanel::showStandardMeterContextMenu(QWidget* source,
                                               const QPoint& position)
{
    QMenu menu(source);

    bool firstHeader = true;
    const auto addHeader = [&menu, &firstHeader](const QString& text) {
        if (!firstHeader) {
            menu.addSeparator();
        }
        firstHeader = false;
        QLabel* label = new QLabel(text);
        label->setStyleSheet(
            "color:#8090a0; font-size:10px; font-weight:bold; "
            "padding:4px 8px 2px 8px;");
        QWidgetAction* action = new QWidgetAction(&menu);
        action->setDefaultWidget(label);
        action->setEnabled(false);
        menu.addAction(action);
    };

    // ANAN fork build 680: which meter -- this S-meter or the multi meter
    // (build 735: the fork's own). The multi meter's own option is its face;
    // the options below it are this S-meter's and are not shown for it.
    if (m_ananMm) {
        addHeader(QStringLiteral("Meter"));
        QActionGroup* styleGroup = new QActionGroup(&menu);
        const auto addStyle = [&](const QString& text, bool mm) {
            QAction* action = menu.addAction(text);
            action->setCheckable(true);
            action->setChecked(m_ananMmShown == mm);
            styleGroup->addAction(action);
            connect(action, &QAction::triggered, this, [this, mm]() {
                m_ananMmShown = mm;
                applyMeterStyle();
                auto& s = AppSettings::instance();
                s.setValue(QStringLiteral("AnanMeterStyle"),
                           mm ? QStringLiteral("AnanMM") : QStringLiteral("Aether"));
                s.save();
            });
        };
        addStyle(QStringLiteral("S-Meter"), false);
        addStyle(QStringLiteral("Multi Meter"), true);
        if (m_ananMmShown) {
            addHeader(QStringLiteral("Face"));
            QActionGroup* faceGroup = new QActionGroup(&menu);
            const auto addFace = [&](const QString& text, AnanMultiMeterWidget::Face face) {
                QAction* action = menu.addAction(text);
                action->setCheckable(true);
                action->setChecked(m_ananMm->face() == face);
                faceGroup->addAction(action);
                connect(action, &QAction::triggered, this, [this, face]() {
                    m_ananMm->setFace(face);
                    auto& s = AppSettings::instance();
                    s.setValue(QStringLiteral("AnanMmFace"),
                               face == AnanMultiMeterWidget::Face::Dark
                                   ? QStringLiteral("Dark") : QStringLiteral("Light"));
                    s.save();
                });
            };
            addFace(QStringLiteral("Light"), AnanMultiMeterWidget::Face::Light);
            addFace(QStringLiteral("Dark"), AnanMultiMeterWidget::Face::Dark);
            // Build 739 (operator, 25.11): the dimming of the transmit scales
            // on receive can be switched off.
            menu.addSeparator();
            QAction* shadow = menu.addAction(QStringLiteral("Shadow TX scales"));
            shadow->setCheckable(true);
            shadow->setChecked(m_ananMm->shadowTxScales());
            connect(shadow, &QAction::toggled, this, [this](bool on) {
                m_ananMm->setShadowTxScales(on);
                auto& s = AppSettings::instance();
                s.setValue(QStringLiteral("AnanMmShadowTx"),
                           on ? QStringLiteral("True") : QStringLiteral("False"));
                s.save();
            });
            // Build 766 (operator, 26.11): the applets' gauges this meter
            // repeats -- Mic: Compression, ALC Gain, ALC; TX: RF Pwr, SWR --
            // hidden while it is up, or not.
            QAction* hideDup = menu.addAction(QStringLiteral("Hide duplicate gauges"));   // build 768: shorter
            hideDup->setCheckable(true);
            hideDup->setChecked(AppSettings::instance()
                .value(QStringLiteral("AnanMmHideDuplicates"), QStringLiteral("True")).toString()
                == QLatin1String("True"));
            hideDup->setToolTip(QStringLiteral(
                "While the multi meter is shown, hide the gauges it repeats:\n"
                "Mic applet -- Compression, ALC Gain, ALC; TX applet -- RF Pwr, SWR.\n"
                "With the S-meter: TX applet -- RF Pwr and SWR (Icom vintage meter: RF Pwr)."));
            connect(hideDup, &QAction::toggled, this, [this](bool on) {
                auto& s = AppSettings::instance();
                s.setValue(QStringLiteral("AnanMmHideDuplicates"),
                           on ? QStringLiteral("True") : QStringLiteral("False"));
                s.save();
                syncMicMeterDuplicates();
            });
            menu.exec(source->mapToGlobal(position));
            return;
        }
    }

    // Build 816 (operator, 27.11): with the Icom vintage meter on (View >
    // Appearance > Meters) the face choice is just Light / Dark, as in the
    // Multi Meter's menu; the drawn face themes otherwise.
    if (vintageMeter()) {
        addHeader(QStringLiteral("Face"));
        QActionGroup* photoGroup = new QActionGroup(&menu);
        const std::pair<const char*, int> photos[] = {{"Light", 1}, {"Dark", 0}};
        for (const auto& ph : photos) {
            QAction* action = menu.addAction(QString::fromLatin1(ph.first));
            action->setCheckable(true);
            action->setChecked(vintageMeterVariant() == ph.second);
            photoGroup->addAction(action);
            const int variant = ph.second;
            connect(action, &QAction::triggered, this,
                    [this, variant]() { setVintageMeterVariant(variant); });
        }
    } else {
        addHeader(QStringLiteral("Face theme"));
        QActionGroup* faceThemeGroup = new QActionGroup(&menu);
        struct FaceThemeAction {
            const char* label;
            const char* id;
            const char* objectName;
        };
        static constexpr FaceThemeAction faceThemes[] = {
            {"Aether default", "aether-default", "standardSMeterAetherFaceThemeAction"},
            {"Classic warm", "classic-warm", "standardSMeterClassicFaceThemeAction"},
            {"Dark-room uplight", "dark-room-uplight", "standardSMeterUplightFaceThemeAction"},
            {"Graphite dark", "graphite-dark", "standardSMeterDarkFaceThemeAction"},
        };
        for (const FaceThemeAction& faceTheme : faceThemes) {
            const QString id = QString::fromLatin1(faceTheme.id);
            QAction* action = menu.addAction(QString::fromLatin1(faceTheme.label));
            action->setObjectName(QString::fromLatin1(faceTheme.objectName));
            action->setCheckable(true);
            action->setChecked(m_vuFaceTheme == id);
            faceThemeGroup->addAction(action);
            connect(action, &QAction::triggered, this, [this, id]() {
                m_vuFaceTheme = MeterSettings::normalizeFaceTheme(id);
                m_sMeter->setFaceTheme(analogMeterFaceThemeFromId(
                    m_vuFaceTheme, AnalogMeterFaceTheme::AetherDefault));
                persistVuMeterSettings();
            });
        }
    }

    // Build 818 (operator, 27.11): the Icom vintage meter always shows power
    // on transmit, so its menu has no TX Select.
    QActionGroup* txGroup = nullptr;
    if (!vintageMeter()) {
        addHeader(QStringLiteral("TX Select"));
        txGroup = new QActionGroup(&menu);
    }
    for (int i = 0; txGroup && i < MeterSettings::txMeterItems().size(); ++i) {
        QAction* action = menu.addAction(MeterSettings::txMeterItems()[i]);
        action->setCheckable(true);
        action->setChecked(i == m_vuTxSelect);
        txGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, i]() {
            m_vuTxSelect = i;
            m_sMeter->setTxMode(MeterSettings::txMeterItems()[i]);
            persistVuMeterSettings();
        });
    }

    addHeader(QStringLiteral("RX Select"));
    QActionGroup* rxGroup = new QActionGroup(&menu);
    for (int i = 0; i < MeterSettings::rxMeterItems().size(); ++i) {
        QAction* action = menu.addAction(MeterSettings::rxMeterItems()[i]);
        action->setCheckable(true);
        action->setChecked(i == m_vuRxSelect);
        rxGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, i]() {
            m_vuRxSelect = i;
            m_sMeter->setRxMode(MeterSettings::rxMeterItems()[i]);
            persistVuMeterSettings();
        });
    }

    addHeader(QStringLiteral("Peak Hold"));
    QAction* peakAction = menu.addAction(QStringLiteral("Enabled"));
    peakAction->setCheckable(true);
    peakAction->setChecked(m_vuPeakHoldEnabled);
    connect(peakAction, &QAction::toggled, this, [this](bool enabled) {
        m_vuPeakHoldEnabled = enabled;
        m_sMeter->setPeakHoldEnabled(enabled);
        persistVuMeterSettings();
    });

    addHeader(QStringLiteral("Decay speed"));
    QActionGroup* decayGroup = new QActionGroup(&menu);
    for (const QString& decay : MeterSettings::decayItems()) {
        QAction* action = menu.addAction(decay);
        action->setCheckable(true);
        action->setChecked(decay == m_vuPeakDecayRate);
        decayGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, decay]() {
            m_vuPeakDecayRate = decay;
            m_sMeter->setPeakDecayRate(decay);
            if (decay == QStringLiteral("Fast")) {
                m_sMeter->setPeakHoldTimeMs(200);
            } else if (decay == QStringLiteral("Slow")) {
                m_sMeter->setPeakHoldTimeMs(1000);
            } else {
                m_sMeter->setPeakHoldTimeMs(500);
            }
            persistVuMeterSettings();
        });
    }

    menu.addSeparator();
    QAction* resetAction = menu.addAction(QStringLiteral("Reset Peak Hold"));
    connect(resetAction, &QAction::triggered,
            m_sMeter, &SMeterWidget::resetPeak);

    // Build 898: the multi meter's option, here too (one setting for both).
    if (m_ananMm) {
        menu.addSeparator();
        QAction* hideDup = menu.addAction(QStringLiteral("Hide duplicate gauges"));
        hideDup->setCheckable(true);
        hideDup->setChecked(AppSettings::instance()
            .value(QStringLiteral("AnanMmHideDuplicates"), QStringLiteral("True")).toString()
            == QLatin1String("True"));
        hideDup->setToolTip(QStringLiteral(
            "While the S-meter is shown, hide the TX applet's gauges it repeats:\n"
            "RF Pwr and SWR (Icom vintage meter: RF Pwr). Multi meter: also the Mic applet's."));
        connect(hideDup, &QAction::toggled, this, [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue(QStringLiteral("AnanMmHideDuplicates"),
                       on ? QStringLiteral("True") : QStringLiteral("False"));
            s.save();
            syncMicMeterDuplicates();
        });
    }

    menu.exec(source->mapToGlobal(position));
}

void AppletPanel::rebuildStackOrder()
{
    // Remove all items from layout without reparenting (avoids visibility issues)
    while (m_stack->count() > 0) {
        auto* item = m_stack->takeAt(0);
        delete item;  // deletes the layout item, NOT the widget
    }
    // Build 894: the second panel's stack too.
    while (m_stack2 && m_stack2->count() > 0)
        delete m_stack2->takeAt(0);
    // Re-add in current order.  Skip containers the panel does not currently
    // own: floating ones live in their own window, and canvas ones are
    // children of a WorkspaceCanvas (RFC #4887 phase 3).  Adding either here
    // would steal it back out of its placement mid-rebuild.
    for (const auto& entry : m_appletOrder) {
        auto* cw = qobject_cast<ContainerWidget*>(entry.widget);
        if (cw && (cw->isFloating() || cw->isOnCanvas()))
            continue;
        // Build 894: in two-panel mode a tile of the second panel goes there
        // (addWidget reparents it from the other panel's stack).
        if (m_stack2 && inSecond(entry))
            m_stack2->addWidget(entry.widget);
        else
            m_stack->addWidget(entry.widget);
    }
    m_stack->addStretch(1);  // factor 1: absorb all surplus, pin tiles to sizeHint (#3461)
    if (m_stack2)
        m_stack2->addStretch(1);
}

// ── ANAN fork build 894: two side panels ────────────────────────────────────

bool AppletPanel::inSecond(const AppletEntry& entry) const
{
    return m_dualMode && m_secondIds.contains(entry.id);
}

void AppletPanel::applyOrderIds(const QStringList& ids)
{
    // The listed ids first, in that order; the rest keep their relative order
    // after them (as the constructor's restore does for new applets).
    QVector<AppletEntry> reordered;
    QVector<AppletEntry> rest = m_appletOrder;
    for (const QString& id : ids) {
        for (int i = 0; i < rest.size(); ++i) {
            if (rest[i].id == id) {
                reordered.append(rest[i]);
                rest.remove(i);
                break;
            }
        }
    }
    reordered.append(rest);
    m_appletOrder = reordered;
}

void AppletPanel::setDualMode(bool on)
{
    if (on == m_dualMode || !m_second)
        return;
    auto& st = AppSettings::instance();
    m_dualMode = on;
    if (on) {
        // The two-panel layout has its own memory; the one-panel order
        // ("AppletOrder") is left as it is. First time: the current order,
        // the second panel empty.
        const QString dual = st.value(QStringLiteral("AppletOrderDual")).toString();
        if (!dual.isEmpty())
            applyOrderIds(dual.split(QLatin1Char(','), Qt::SkipEmptyParts));
        m_secondIds.clear();
        for (const QString& id : st.value(QStringLiteral("AppletSecondPanel")).toString()
                                     .split(QLatin1Char(','), Qt::SkipEmptyParts))
            m_secondIds.insert(id);
    } else {
        const QString single = st.value(QStringLiteral("AppletOrder")).toString();
        applyOrderIds(single.isEmpty() ? kDefaultOrder
                                       : single.split(QLatin1Char(','), Qt::SkipEmptyParts));
    }
    rebuildStackOrder();
    // Shown by MainWindow once it is in the splitter (placeSecondPanel).
    if (!on)
        m_second->hide();
    scheduleFitWidth();
}

void AppletPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    // The second panel shows and hides with this one (the title bar's
    // buttons, the canvas mode, the minimal mode all act on this panel).
    if (!ev->spontaneous() && m_second && m_dualMode && m_second->parentWidget() != this)
        m_second->show();   // only once it is out of this panel (in the splitter)
}

void AppletPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    if (!ev->spontaneous() && m_second && m_second->isVisible())
        m_second->hide();
}

QList<AppletPanel::AppletCatalogEntry> AppletPanel::appletCatalog() const
{
    // THE category taxonomy — a starting point, deliberately one flat table
    // so re-homing an applet is a one-line edit.  Order here is category
    // FIRST-SEEN order and becomes the palette's menu order; applets within
    // a category keep panel order.
    static const QMap<QString, QString> kCategory = {
        {QStringLiteral("RX"),    QStringLiteral("Receive")},
        {QStringLiteral("WFM"),   QStringLiteral("Receive")},
        {QStringLiteral("MPAN"),  QStringLiteral("Receive")},
        {QStringLiteral("TX"),    QStringLiteral("Transmit")},
        {QStringLiteral("P/CW"),  QStringLiteral("Transmit")},
        {QStringLiteral("TUN"),   QStringLiteral("Transmit")},
        {QStringLiteral("AMP"),   QStringLiteral("Amplifiers")},
        {QStringLiteral("ACOM"),  QStringLiteral("Amplifiers")},
        {QStringLiteral("SPE"),   QStringLiteral("Amplifiers")},
        {QStringLiteral("KPA500"), QStringLiteral("Amplifiers")},
        {QStringLiteral("KAT500"), QStringLiteral("Transmit")},
        {QStringLiteral("KXPA100"), QStringLiteral("Transmit")},
        {QStringLiteral("VKAMP"), QStringLiteral("Amplifiers")},
        {QStringLiteral("KPA1500"), QStringLiteral("Amplifiers")},
        {QStringLiteral("RFKIT"), QStringLiteral("Amplifiers")},
        {QStringLiteral("EQ"),    QStringLiteral("Audio & DSP")},
        {QStringLiteral("TXDSP"), QStringLiteral("Audio & DSP")},
        {QStringLiteral("WAVE"),  QStringLiteral("Audio & DSP")},
        {QStringLiteral("PWR"),   QStringLiteral("Metering")},
        {QStringLiteral("LP100"), QStringLiteral("Metering")},
        {QStringLiteral("AG"),    QStringLiteral("Antennas & Switching")},
        {QStringLiteral("SS"),    QStringLiteral("Antennas & Switching")},
        {QStringLiteral("BAND"),  QStringLiteral("Receive")},   // build 858
        {QStringLiteral("CAT"),   QStringLiteral("Integration")},
        {QStringLiteral("DRM"),   QStringLiteral("Audio & DSP")},
        {QStringLiteral("DAX"),   QStringLiteral("Integration")},
        {QStringLiteral("IQ"),    QStringLiteral("Integration")},
        {QStringLiteral("TCI"),   QStringLiteral("Integration")},
        {QStringLiteral("MQTT"),  QStringLiteral("Integration")},
        {QStringLiteral("CW"),    QStringLiteral("Transmit")},
        {QStringLiteral("PS"),    QStringLiteral("Transmit")},
        {QStringLiteral("DIV"),   QStringLiteral("Receive")},   // build 1184
        {QStringLiteral("FM"),    QStringLiteral("Transmit")},  // build 1230
        {QStringLiteral("REC"),   QStringLiteral("Transmit")},  // build 1240
        {QStringLiteral("RADE"),  QStringLiteral("Integration")},
        {QStringLiteral("PROF"),  QStringLiteral("Station")},
    };

    QList<AppletCatalogEntry> out;
    out.reserve(m_appletOrder.size() + 1);
    // The VU/S-Meter container is created directly on the manager rather
    // than through makeEntry (it predates the m_appletOrder plumbing), so
    // the iteration below never sees it — the one applet that needs an
    // explicit row (8600 field report: "where is the VU meter?").
    if (m_sMeterContainer) {
        out.append({QStringLiteral("VU"), m_sMeterContainer->title(),
                    QStringLiteral("Metering")});
    }
    // Every applet, ALWAYS — the catalog is the recall universe (red-team
    // B1) and the palette's taxonomy, and FILTERING here was the 8600
    // amplifier regression: the catalog is snapshotted at construction,
    // before any radio connects, so hardware detected later (TGXL/PGXL
    // discovery is post-connect) stayed missing from the palette — and
    // from workspace recall — forever.  Availability is a LIVE question,
    // answered per menu-open through appletHardwareAvailable().
    for (const auto& entry : m_appletOrder) {
        AppletCatalogEntry e;
        e.id = entry.id;
        if (auto* c = qobject_cast<ContainerWidget*>(entry.widget)) {
            e.title = c->title();
        }
        if (e.title.isEmpty()) {
            e.title = entry.id;
        }
        e.category = kCategory.value(entry.id, QStringLiteral("Other"));
        out.append(e);
    }
    return out;
}

bool AppletPanel::appletHardwareAvailable(const QString& id) const
{
    // The bar's own record — BarButton::hardwareAvailable, driven by
    // markHardwareConditional()/updateHardwareAvailability() — read LIVE,
    // so the palette greys exactly what the bar currently hides (review
    // M3) and recovers the moment detection flips it.
    for (const auto& bb : m_barButtons) {
        if (bb.id == id) {
            return bb.hardwareAvailable;
        }
    }
    return true;   // no bar record: not hardware-conditional
}

QStringList AppletPanel::appletIds() const
{
    QStringList ids;
    ids.reserve(m_appletOrder.size());
    for (const auto& entry : m_appletOrder)
        ids.append(entry.id);
    return ids;
}

void AppletPanel::saveOrder()
{
    QStringList ids;
    for (const auto& entry : m_appletOrder)
        ids.append(entry.id);
    // Build 894: the two-panel layout is remembered on its own.
    if (m_dualMode) {
        QStringList second;
        for (const auto& entry : m_appletOrder)
            if (m_secondIds.contains(entry.id))
                second.append(entry.id);
        AppSettings::instance().setValue("AppletOrderDual", ids.join(","));
        AppSettings::instance().setValue("AppletSecondPanel", second.join(","));
    } else {
        AppSettings::instance().setValue("AppletOrder", ids.join(","));
    }
    AppSettings::instance().save();
}

void AppletPanel::setAppletVisible(const QString& id, bool visible)
{
    for (const auto& entry : m_appletOrder) {
        if (entry.id != id) continue;
        if (auto* c = qobject_cast<ContainerWidget*>(entry.widget)) {
            // A popped-out tile hides its window, not its content: the re-enable path
            // (the toggled handler) only shows window(), so hiding the container inside
            // the floating window would leave it empty for good (#4508).
            if (c->isFloating()) {
                if (auto* w = c->window())
                    w->setVisible(visible);
                // Keep the container itself shown: it is the window's content,
                // and the window is what visibility means for a floating tile.
                c->setContainerVisible(c->isPresentationManaged() ? visible : true);
                if (entry.btn) {
                    QSignalBlocker b(entry.btn);
                    entry.btn->setChecked(visible);
                }
                return;
            }
            c->setContainerVisible(visible);
        } else if (entry.widget) {
            entry.widget->setVisible(visible);
        }
        if (entry.btn) {
            QSignalBlocker b(entry.btn);
            entry.btn->setChecked(visible);
        }
        return;
    }

    // Fall through to the container manager — some applets
    // (CEQ, CMP, CHAIN since #1713 Phase 4b) live as sub-containers
    // inside a composite tile rather than as standalone AppletEntry
    // instances, so the legacy id lookup misses them.  Try case-
    // insensitively since MainWindow calls use upper-case while the
    // container IDs are lower-case.
    if (m_containerMgr) {
        if (auto* c = m_containerMgr->container(id.toLower())) {
            c->setContainerVisible(visible);
        }
    }
}

// ANAN fork build 1210: whether anything is open in this panel itself -- a
// tile in the applet stack, or the S-Meter docked at its top. Popped-out
// tiles, canvas items and the second panel's tiles are not in it. Explicit
// hide flags are read (isHidden), so the answer holds while the column
// itself is hidden.
bool AppletPanel::hasPanelApplets() const
{
    if (m_sMeterContainer && m_sMeterContainer->parentWidget() == m_meterColumn
        && !m_sMeterContainer->isHidden())
        return true;
    if (!m_scrollArea || !m_scrollArea->widget())
        return true;   // nothing known: as before
    const auto kids = m_scrollArea->widget()->findChildren<QWidget*>(
        QString(), Qt::FindDirectChildrenOnly);
    for (QWidget* w : kids) {
        if (w == m_dropIndicator)
            continue;
        if (!w->isHidden())
            return true;
    }
    return false;
}

void AppletPanel::updateEmptyState()
{
    const bool empty = !hasPanelApplets();
    QWidget* const host = parentWidget();
    // Detached: the panel is the content of its own top-level window.
    const bool detached = host && host->isWindow() && window() == host;
    if (empty != m_emptyShown) {
        m_emptyShown = empty;
        if (m_meterColumn)
            m_meterColumn->setVisible(!empty);
        if (m_vBar)
            m_vBar->setVisible(!empty);
        if (m_emptyFiller)
            m_emptyFiller->setVisible(empty);
        qInfo().noquote() << "AppletPanel:" << (empty ? "no applet open -- the scroll hidden"
                                                       : "an applet open -- the scroll back")
                          << (detached ? "(detached window)" : "");
        if (detached && !empty) {
            int h = m_fullFloatHeight;
            if (h <= 0)
                h = AppSettings::instance().value(QStringLiteral("AppletPanelFloatFullHeight"), 720).toInt();
            if (h > host->height())
                host->resize(host->width(), h);
        }
    }
    if (!empty || !detached || !host->layout())
        return;
    // Empty and detached: the window as tall as its buttons (the drawer too,
    // when open). Kept so while it stays empty.
    host->layout()->activate();
    const int target = host->layout()->sizeHint().height();
    if (target <= 0 || target == host->height())
        return;
    if (host->height() > target) {
        m_fullFloatHeight = host->height();
        AppSettings::instance().setValue(QStringLiteral("AppletPanelFloatFullHeight"), m_fullFloatHeight);
        AppSettings::instance().save();
    }
    host->resize(host->width(), target);
}

void AppletPanel::setPooDooActiveSide(PooDooSide side)
{
    if (!m_containerMgr) return;
    // Containers tagged as TX-only or RX-only.  CEQ has dedicated
    // tiles per side ("ceq" = TX, "ceq-rx" = RX), as do GATE / CMP /
    // TUBE / PUDU once Phases 7.2-7.5 ship (their RX siblings will
    // join this list as they're added).  DESS and REVERB are TX-only
    // — they hide entirely on RX and reappear on TX.
    static const QStringList kTxOnly{
        QStringLiteral("ceq"),
        QStringLiteral("dess"),
        QStringLiteral("gate"),
        QStringLiteral("cmp"),
        QStringLiteral("tube"),
        QStringLiteral("pudu"),
        QStringLiteral("reverb"),
    };
    static const QStringList kRxOnly{
        QStringLiteral("ceq-rx"),
        QStringLiteral("gate-rx"),
        QStringLiteral("cmp-rx"),
        QStringLiteral("tube-rx"),
        QStringLiteral("pudu-rx"),
        QStringLiteral("dsp-rx"),
    };
    const bool txActive = (side == PooDooSide::Tx);

    auto applyVisibility = [this](const QStringList& ids, bool visible) {
        for (const auto& id : ids) {
            if (auto* c = m_containerMgr->container(id)) {
                // ANAN fork build 1067: a popped-out tile shows or hides its
                // window, not its content -- hiding the container inside it
                // left an empty dark window on screen (as setAppletVisible,
                // #4508).
                if (c->isFloating()) {
                    if (QWidget* w = c->window())
                        w->setVisible(visible);
                    c->setContainerVisible(c->isPresentationManaged() ? visible : true);
                    continue;
                }
                // Force the underlying QWidget visibility too — insertChildWidget
                // calls show() directly which can leave m_visible=true while the
                // user's saved tab says hide.  setContainerVisible() short-circuits
                // when m_visible already matches, so call QWidget::setVisible
                // unconditionally to reconcile.
                c->setContainerVisible(visible);
                c->setVisible(visible);
            }
        }
    };
    applyVisibility(kTxOnly, txActive && !m_txAudioPathBlocked);
    applyVisibility(kRxOnly, !txActive);

    // If the parent tx_dsp container is currently floating, the set of
    // visible children just changed — its sizeHint shrank or grew but
    // the floating window won't refit on its own.  Defer one event-loop
    // tick so child layouts (e.g. ClientChainWidget, which dynamically
    // setFixedHeight()s itself based on row count) finish recalculating
    // before we read sizeHint.
    if (auto* parent = m_containerMgr->container("tx_dsp")) {
        if (parent->isFloating()) {
            if (QWidget* win = parent->window()) {
                QTimer::singleShot(0, win, [win]() {
                    win->adjustSize();
                });
            }
        }
    }
}

void AppletPanel::setTxAudioPathBlocked(bool blocked)
{
    if (m_txAudioPathBlocked == blocked) return;
    m_txAudioPathBlocked = blocked;
    if (!m_clientChainApplet) return;
    setPooDooActiveSide(m_clientChainApplet->activeTab() == ClientChainApplet::ChainMode::Tx
        ? PooDooSide::Tx : PooDooSide::Rx);
}

void AppletPanel::setScrollBarOnLeft(bool onLeft)
{
    if (!m_scrollArea) return;
    // Scroll bar to the outside edge (against the window edge when docked
    // left). Build 734: the bar is its own widget beside the S-Meter / applet
    // column; it moves to the other side of the column instead of the area
    // mirroring itself.
    if (m_scrollRow && m_vBar) {
        m_scrollRow->removeWidget(m_vBar);
        m_scrollRow->insertWidget(onLeft ? 0 : -1, m_vBar);
    }
    // Build 894: the second panel is on the other wall -- its bar on its
    // own outside edge.
    if (m_scrollRow2 && m_vBar2) {
        m_scrollRow2->removeWidget(m_vBar2);
        m_scrollRow2->insertWidget(onLeft ? -1 : 0, m_vBar2);
    }
}

void AppletPanel::setVintageMeter(bool on)
{
    if (m_sMeter)
        m_sMeter->setPhotoFace(on);
    auto& st = AppSettings::instance();
    st.setValue(QStringLiteral("SMeterPhotoFace"),
                on ? QStringLiteral("True") : QStringLiteral("False"));
    st.save();
    syncMicMeterDuplicates();   // build 898: the vintage face repeats only the power
}

void AppletPanel::setVintageMeterVariant(int variant)
{
    variant = variant == 1 ? 1 : 0;
    if (m_sMeter)
        m_sMeter->setPhotoVariant(variant);
    auto& st = AppSettings::instance();
    st.setValue(QStringLiteral("SMeterPhotoVariant"),
                variant == 1 ? QStringLiteral("light") : QStringLiteral("dark"));
    st.save();
}

int AppletPanel::vintageMeterVariant() const
{
    if (m_sMeter)
        return m_sMeter->photoVariant();
    return AppSettings::instance().value(QStringLiteral("SMeterPhotoVariant"),
                                         QStringLiteral("dark")).toString()
               == QStringLiteral("light") ? 1 : 0;
}

bool AppletPanel::vintageMeter() const
{
    return m_sMeter ? m_sMeter->photoFace()
                    : AppSettings::instance().value(QStringLiteral("SMeterPhotoFace"),
                                                    QStringLiteral("False")).toString()
                          == QStringLiteral("True");
}

void AppletPanel::resetOrder()
{
    // Reorder m_appletOrder to match kDefaultOrder
    QVector<AppletEntry> reordered;
    for (const auto& id : kDefaultOrder) {
        for (int i = 0; i < m_appletOrder.size(); ++i) {
            if (m_appletOrder[i].id == id) {
                reordered.append(m_appletOrder[i]);
                m_appletOrder.remove(i);
                break;
            }
        }
    }
    reordered.append(m_appletOrder);
    m_appletOrder = reordered;
    // Build 894: in two-panel mode the reset is of that layout -- default
    // order, everything back in this panel.
    if (m_dualMode) {
        m_secondIds.clear();
        rebuildStackOrder();
        AppSettings::instance().remove("AppletOrderDual");
        AppSettings::instance().remove("AppletSecondPanel");
        AppSettings::instance().save();
        return;
    }
    rebuildStackOrder();
    AppSettings::instance().remove("AppletOrder");
    AppSettings::instance().save();
}

void AppletPanel::placeDropIndicator(int localY, bool second)
{
    QScrollArea* area = second ? m_scrollArea2 : m_scrollArea;
    if (!area || !area->widget() || !m_dropIndicator)
        return;
    QWidget* content = area->widget();
    m_dropIndicator->setVisible(true);
    const int idx = dropIndexFromY(localY, second);
    int indicatorY = 0;
    bool indicatorPlaced = false;
    auto isDockedVisible = [this, second](const AppletEntry& entry) {
        auto* w = entry.widget;
        if (!w || !w->isVisible()) return false;
        if (auto* cw = qobject_cast<ContainerWidget*>(w); cw && cw->isFloating())
            return false;
        return inSecond(entry) == second;   // build 894: this panel's tiles only
    };
    for (int i = idx; i < m_appletOrder.size(); ++i) {
        const auto& entry = m_appletOrder[i];
        if (!isDockedVisible(entry)) continue;
        if (auto* title = entry.titleBar) {
            indicatorY = title->mapTo(content, QPoint(0, 0)).y();
            indicatorPlaced = true;
            break;
        }
    }
    if (!indicatorPlaced) {
        for (int i = m_appletOrder.size() - 1; i >= 0; --i) {
            const auto& entry = m_appletOrder[i];
            if (!isDockedVisible(entry)) continue;
            if (auto* w = entry.widget) {
                indicatorY = w->mapTo(content, QPoint(0, w->height())).y();
                break;
            }
        }
    }
    m_dropIndicator->setParent(content);
    m_dropIndicator->setGeometry(4, indicatorY - 1, content->width() - 8, 2);
    m_dropIndicator->show();
    m_dropIndicator->raise();
}

// ANAN-100D port: drag a tile's title bar out of the panel to float it, drag
// a floating tile's title bar onto the panel to dock it at that place.
void AppletPanel::installDockDropHandlers()
{
    if (!m_containerMgr)
        return;
    // Build 894: in two-panel mode the second panel is "the panel" too -- a
    // tile dragged between the two tears off over the panadapter and docks
    // where it is released.
    auto overPanel = [this](const QPoint& g) {
        if (isVisible() && rect().contains(mapFromGlobal(g)))
            return true;
        return m_dualMode && m_second && m_second->isVisible()
            && m_second->rect().contains(m_second->mapFromGlobal(g));
    };
    // 0: no stack under g; 1: this panel's; 2: the second panel's.
    auto overStack = [this](const QPoint& g) {
        if (m_scrollArea && m_scrollArea->isVisible()
            && m_scrollArea->rect().contains(m_scrollArea->mapFromGlobal(g)))
            return 1;
        if (m_dualMode && m_scrollArea2 && m_scrollArea2->isVisible()
            && m_scrollArea2->rect().contains(m_scrollArea2->mapFromGlobal(g)))
            return 2;
        return 0;
    };
    m_containerMgr->setDockDropHandlers(
        overPanel,
        [this, overStack](const QPoint& g, bool active) {
            if (!m_dropIndicator)
                return;
            const int over = active ? overStack(g) : 0;
            if (over == 1)
                placeDropIndicator(m_scrollArea->widget()->mapFromGlobal(g).y(), false);
            else if (over == 2)
                placeDropIndicator(m_scrollArea2->widget()->mapFromGlobal(g).y(), true);
            else
                m_dropIndicator->setVisible(false);
        },
        [this, overStack](ContainerWidget* c, const QPoint& g) {
            const int over = c ? overStack(g) : 0;
            if (over == 0)
                return false;
            const bool second = over == 2;
            QScrollArea* area = second ? m_scrollArea2 : m_scrollArea;
            const int dropIdxBefore = dropIndexFromY(area->widget()->mapFromGlobal(g).y(), second);
            m_containerMgr->dockContainer(c->id());   // back into its own slot
            int srcIdx = -1;
            for (int i = 0; i < m_appletOrder.size(); ++i) {
                if (m_appletOrder[i].widget == c) { srcIdx = i; break; }
            }
            if (srcIdx >= 0)
                moveEntryTo(srcIdx, dropIdxBefore, second);
            return true;
        });
}

int AppletPanel::dropIndexFromY(int localY, bool second) const
{
    QScrollArea* area = second ? m_scrollArea2 : m_scrollArea;
    if (!area || !area->widget())
        return 0;
    int idx = 0;
    for (int i = 0; i < m_appletOrder.size(); ++i) {
        auto* w = m_appletOrder[i].widget;
        if (!w) continue;
        if (auto* cw = qobject_cast<ContainerWidget*>(w); cw && cw->isFloating()) continue;
        if (!w->isVisible()) continue;
        if (inSecond(m_appletOrder[i]) != second) continue;   // build 894
        int mid = w->mapTo(area->widget(), QPoint(0, w->height() / 2)).y();
        if (localY > mid) idx = i + 1;
    }
    return idx;
}

// ANAN fork build 894: move m_appletOrder[srcIdx] to before `dropIdx` (an
// index into the order as it is now) and, in two-panel mode, into the
// second panel or out of it. The order is one list; each panel shows its
// own tiles in that list's order.
void AppletPanel::moveEntryTo(int srcIdx, int dropIdx, bool toSecond)
{
    if (srcIdx < 0 || srcIdx >= m_appletOrder.size())
        return;
    const QString id = m_appletOrder[srcIdx].id;
    const bool sideChanges = m_dualMode && (m_secondIds.contains(id) != toSecond);
    if (dropIdx > srcIdx) --dropIdx;
    dropIdx = std::clamp(dropIdx, 0, int(m_appletOrder.size()) - 1);
    if (dropIdx == srcIdx && !sideChanges)
        return;
    if (dropIdx != srcIdx) {
        auto entry = m_appletOrder[srcIdx];
        m_appletOrder.remove(srcIdx);
        m_appletOrder.insert(dropIdx, entry);
    }
    if (m_dualMode) {
        if (toSecond)
            m_secondIds.insert(id);
        else
            m_secondIds.remove(id);
    }
    rebuildStackOrder();
    saveOrder();
}

// Conditional-presence setters for hardware-dependent tiles (tuner,
// amplifier, Antenna Genius).  MainWindow calls these when the
// corresponding device is discovered / lost; the tray button shows
// and the container becomes available.  Float state is restored
// automatically by the one-shot legacy migration in makeEntry.

// Mark a bar button as hardware-available / unavailable and propagate
// the change to the applet's checked state.  Show/hide of the button
// itself is left to applyBarLayout() so the combined (hardware-available
// ∧ ¬user-hidden) decision lives in one place.
void AppletPanel::updateHardwareAvailability(const QString& id,
                                             const QString& appletKey,
                                             bool hardwareVisible)
{
    for (auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        if (!bb.btn) return;
        const bool wasAvailable = bb.hardwareAvailable;
        bb.hardwareAvailable = hardwareVisible;
        if (hardwareVisible) {
            // First-time hardware-detect for a button the user hasn't
            // placed yet → append to Active so the picker shows it and
            // the bar can render it.  If the user has explicitly hidden
            // it (m_hiddenButtons), respect that.
            if (!wasAvailable
                && !m_buttonOrder.contains(id)
                && !m_hiddenButtons.contains(id)) {
                m_buttonOrder.append(id);
                saveButtonLayout();
            }
            // Default to this applet's own default when Applet_<id> is unset, not "True":
            // the key is only written by toggle handlers, and the unblocked setChecked
            // below would otherwise open and persist every never-opened tile (#4508).
            const bool savedOn =
                AppSettings::instance()
                    .value(appletKey, bb.defaultOn ? "True" : "False")
                    .toString() == "True";
            if (savedOn && !bb.btn->isChecked()) bb.btn->setChecked(true);
        } else {
            // Preserve the saved checked state (so a later reconnect
            // restores the user's preference) — flip the live button
            // off without rewriting Applet_<id>.
            if (bb.btn->isChecked()) {
                QSignalBlocker block(bb.btn);
                bb.btn->setChecked(false);
            }
        }
        return;
    }
}

void AppletPanel::applyCapabilityVisibility(const QString& id,
                                            const QString& appletKey,
                                            bool available)
{
    // updateHardwareAvailability() unchecks the button with signals blocked (to
    // keep Applet_<id> for reconnect), so the container is never hidden; hide it
    // explicitly. That persists Applet_<id>=False via visibilityChanged, so
    // capture the stored value first and restore it.
    auto& s = AppSettings::instance();
    const bool hadKey = s.contains(appletKey);
    const QVariant saved = hadKey ? s.value(appletKey) : QVariant{};

    updateHardwareAvailability(id, appletKey, available);
    if (!available) {
        setAppletVisible(id, false);
        if (hadKey) {
            s.setValue(appletKey, saved);
        } else {
            // No stored preference before this call, so leave none behind: a
            // fabricated "False" would read as an explicit operator choice and
            // keep the applet closed after reconnecting to a radio that has it.
            s.remove(appletKey);
        }
        s.save();
    }
    applyBarLayout();
}

void AppletPanel::setWfmAvailable(bool available)
{
    // Availability suppresses presentation, never workspace membership or the
    // requested open state. Generic capability hiding emits visibilityChanged
    // and would incorrectly mark this temporarily unavailable tile as closed
    // in the active workspace. The container/window gate also survives recall.
    for (BarButton& button : m_barButtons) {
        if (button.id != QLatin1String("WFM")) {
            continue;
        }
        button.hardwareAvailable = available;
        if (available && !m_buttonOrder.contains(button.id)
            && !m_hiddenButtons.contains(button.id)) {
            m_buttonOrder.append(button.id);
            saveButtonLayout();
        }
        break;
    }
    if (ContainerWidget* container = m_containerMgr->container(QStringLiteral("WFM"))) {
        container->setPresentationAvailable(available);
    }
    applyBarLayout();
}

void AppletPanel::setDrmButtonShown(bool shown)
{
    // ANAN fork build 1187: as setWfmAvailable -- the button leaves the bar and
    // the tile is not presented, while the workspace and Applet_DRM are kept,
    // so switching it back on restores the DRM applet as it was.
    for (BarButton& button : m_barButtons) {
        if (button.id != QLatin1String("DRM"))
            continue;
        button.hardwareAvailable = shown;
        if (shown && !m_buttonOrder.contains(button.id)
            && !m_hiddenButtons.contains(button.id)) {
            m_buttonOrder.append(button.id);
            saveButtonLayout();
        }
        break;
    }
    if (ContainerWidget* container = m_containerMgr->container(QStringLiteral("DRM")))
        container->setPresentationAvailable(shown);
    applyBarLayout();
}

void AppletPanel::setRadioFilterWidths(const QList<int>& widthsHz)
{
    if (m_rxApplet)
        m_rxApplet->setRadioFilterWidths(widthsHz);
}

void AppletPanel::setRadioFilterControl(const RxFilterControl& control)
{
    if (m_rxApplet) {
        m_rxApplet->setRadioFilterControl(control);
    }
}

void AppletPanel::setMicLevelMeterState(MicMeterSessionState session,
                                        bool available)
{
    if (m_phoneCwApplet)
        m_phoneCwApplet->setMicLevelMeterState(session, available);
}

void AppletPanel::setSelectableMicInputs(bool selectable)
{
    if (m_phoneCwApplet)
        m_phoneCwApplet->setSelectableMicInputs(selectable);
}

void AppletPanel::setProfilesVisible(bool visible)
{
    applyCapabilityVisibility(QStringLiteral("PROF"),
                              QStringLiteral("Applet_PROF"), visible);
}

void AppletPanel::setDaxStreamsVisible(bool visible, bool nativeReceive)
{
    // A native slice PCM export provides audio only; IQ and radio-side DAX
    // selectors retain their separate radio stream capability.
    applyCapabilityVisibility(QStringLiteral("DAX"),
                              QStringLiteral("Applet_DAX"), visible || nativeReceive);
    applyCapabilityVisibility(QStringLiteral("IQ"),
                              QStringLiteral("Applet_IQ"), visible);
    if (m_phoneCwApplet)
        m_phoneCwApplet->setDaxVisible(visible);
}

void AppletPanel::setHardwareEqVisible(bool visible)
{
    // Note this applet defaults OPEN (makeEntry's defaultOn=true), unlike PROF
    // and DAX. That makes the preference round-trip in
    // applyCapabilityVisibility() load-bearing rather than merely tidy: hiding
    // the container would otherwise persist Applet_EQ=False, and the operator
    // would reconnect a Flex to find the EQ closed for the first time ever.
    applyCapabilityVisibility(QStringLiteral("EQ"),
                              QStringLiteral("Applet_EQ"), visible);
}

void AppletPanel::setTunerVisible(bool visible)
{
    updateHardwareAvailability("TUN", "Applet_TUN", visible);
    applyBarLayout();
}

void AppletPanel::setAmpVisible(bool visible)
{
    updateHardwareAvailability("AMP", "Applet_AMP", visible);
    applyBarLayout();
}

void AppletPanel::setAcomVisible(bool visible)
{
    updateHardwareAvailability("ACOM", "Applet_ACOM", visible);
    applyBarLayout();
}

void AppletPanel::setSpeVisible(bool visible)
{
    updateHardwareAvailability("SPE", "Applet_SPE", visible);
    applyBarLayout();
}

void AppletPanel::setVkampVisible(bool visible)
{
    updateHardwareAvailability("VKAMP", "Applet_VKAMP", visible);
    applyBarLayout();
}

void AppletPanel::setKat500Visible(bool visible)
{
    updateHardwareAvailability("KAT500", "Applet_KAT500", visible);
    applyBarLayout();
}

void AppletPanel::setKxpa100Visible(bool visible)
{
    updateHardwareAvailability("KXPA100", "Applet_KXPA100", visible);
    applyBarLayout();
}

void AppletPanel::setKpa500Visible(bool visible)
{
    updateHardwareAvailability("KPA500", "Applet_KPA500", visible);
    applyBarLayout();
}

void AppletPanel::setKpa1500Visible(bool visible)
{
    updateHardwareAvailability("KPA1500", "Applet_KPA1500", visible);
    applyBarLayout();
}

void AppletPanel::setRfkitVisible(bool visible)
{
    updateHardwareAvailability("RFKIT", "Applet_RFKIT", visible);
    applyBarLayout();
}

// ANAN fork build 1218: the ROT applet's button by the Appearance check box.
void AppletPanel::setRotatorVisible(bool visible)
{
    if (m_rotApplet)
        m_rotApplet->setFeatureEnabled(visible);
    applyCapabilityVisibility(QStringLiteral("ROT"), QStringLiteral("Applet_ROT"), visible);
}

// ANAN fork build 1234: the FM applet's button by the Appearance check box.
void AppletPanel::setFmVisible(bool visible)
{
    if (m_fmApplet)
        m_fmApplet->setFeatureEnabled(visible);
    applyCapabilityVisibility(QStringLiteral("FM"), QStringLiteral("Applet_FM"), visible);
}

// ANAN fork build 1240: the REC applet's button by the Appearance check box;
// off also stops a recording or a playback in progress.
void AppletPanel::setRecVisible(bool visible)
{
    if (m_recApplet)
        m_recApplet->setFeatureEnabled(visible);
    applyCapabilityVisibility(QStringLiteral("REC"), QStringLiteral("Applet_REC"), visible);
}

void AppletPanel::setLpMeterVisible(bool visible)
{
    updateHardwareAvailability("LP100", "Applet_LP100", visible);
    applyBarLayout();
}

void AppletPanel::setAgVisible(bool visible)
{
    updateHardwareAvailability("AG", "Applet_AG", visible);
    applyBarLayout();
}

void AppletPanel::setShackSwitchVisible(bool visible)
{
    updateHardwareAvailability("SS", "Applet_SS", visible);
    applyBarLayout();
}

bool AppletPanel::controlsLocked() const
{
    return ControlsLock::isLocked();
}

void AppletPanel::setControlsLocked(bool locked)
{
    ControlsLock::setLocked(locked);
    m_lockBtn->setText("LOCK");
    m_lockBtn->setChecked(locked);
}

void AppletPanel::setSlice(SliceModel* slice)
{
    m_rxApplet->setSlice(slice);
    if (m_wfmApplet) {
        m_wfmApplet->setSlice(slice);
    }

    // The mode connection used to be made here with no prior disconnect, and
    // MainWindow calls setSlice on every active-slice change — so returning to
    // a slice already visited stacked another handler and setMode fired N
    // times per mode change.  PhoneCwApplet::setSlice now owns both edges of
    // the binding and disconnects the outgoing slice first (#4879).
    m_phoneCwApplet->setSlice(slice);
}

void AppletPanel::setAntennaList(const QStringList& ants)
{
    m_rxApplet->setAntennaList(ants);
}

void AppletPanel::setMaxSlices(int maxSlices)
{
    m_rxApplet->setMaxSlices(maxSlices);
}

void AppletPanel::clearSliceButtons()
{
    m_rxApplet->clearSliceButtons();
}

void AppletPanel::updateSliceButtons(const QList<SliceModel*>& slices, int activeSliceId)
{
    m_rxApplet->updateSliceButtons(slices, activeSliceId);
}

void AppletPanel::setRxDspChainOrder(
    const QVector<AudioEngine::RxChainStage>& stages)
{
    if (!m_containerMgr) return;
    auto* parent = m_containerMgr->container("tx_dsp");
    if (!parent) return;

    auto idFor = [](AudioEngine::RxChainStage s) -> QString {
        switch (s) {
            case AudioEngine::RxChainStage::Eq:    return "ceq-rx";
            case AudioEngine::RxChainStage::Gate:  return "gate-rx";
            case AudioEngine::RxChainStage::Comp:  return "cmp-rx";
            case AudioEngine::RxChainStage::Tube:  return "tube-rx";
            case AudioEngine::RxChainStage::Pudu:  return "pudu-rx";
            case AudioEngine::RxChainStage::None:  return {};
        }
        return {};
    };

    for (auto s : stages) {
        const QString id = idFor(s);
        if (id.isEmpty()) continue;
        auto* child = m_containerMgr->container(id);
        if (!child) continue;
        // ANAN fork build 1067: a popped-out stage stays in its window (see
        // setTxDspChainOrder).
        if (child->isFloating() || child->isOnCanvas()) continue;
        parent->removeChildWidget(child);
        parent->insertChildWidget(-1, child);
    }
}

void AppletPanel::setTxDspChainOrder(
    const QVector<AudioEngine::TxChainStage>& stages)
{
    if (!m_containerMgr) return;
    auto* parent = m_containerMgr->container("tx_dsp");
    if (!parent) return;

    // Map enum → child-container id.  Stages not present in the chain
    // are ignored (they stay wherever they currently sit; their tiles
    // should have been hidden via stageEnabledChanged anyway).
    auto idFor = [](AudioEngine::TxChainStage s) -> QString {
        switch (s) {
            case AudioEngine::TxChainStage::Gate:   return "gate";
            case AudioEngine::TxChainStage::Eq:     return "ceq";
            case AudioEngine::TxChainStage::DeEss:  return "dess";
            case AudioEngine::TxChainStage::Comp:   return "cmp";
            case AudioEngine::TxChainStage::Tube:   return "tube";
            case AudioEngine::TxChainStage::Enh:    return "pudu";
            case AudioEngine::TxChainStage::Reverb: return "reverb";
            case AudioEngine::TxChainStage::None:   return {};
        }
        return {};
    };

    // Pluck each ordered child out of its current position and re-
    // insert at the end.  Walking the list in chain order rebuilds the
    // parent body in the desired order without touching CHAIN itself —
    // CHAIN lives at index 0 and isn't in the ordered set, so it stays
    // put as the earlier siblings migrate to the end around it.
    for (auto s : stages) {
        const QString id = idFor(s);
        if (id.isEmpty()) continue;
        auto* child = m_containerMgr->container(id);
        if (!child) continue;
        // ANAN fork build 1067 (operator, 15.12, a user's video: "pulled an
        // applet out, stopped the radio and closed the program as it was;
        // opened it again -- the detached applet is just dark grey with no
        // content, while the applet itself is back in the panel; x on it and
        // the dark ghost window goes"; AGC-G, AGC-C, RX EQ, Dynamic Tube,
        // RX Poodoo). The chain order was applied to every stage, a floating
        // one too: pulled out of its floating window into the panel behind
        // ContainerManager's back -- the window left empty on screen, the
        // container still marked floating. A popped-out (or canvas) stage
        // stays where it is; it docks back through ContainerManager.
        if (child->isFloating() || child->isOnCanvas()) continue;
        parent->removeChildWidget(child);
        parent->insertChildWidget(-1, child);
    }
}

// ANAN-100D port (operator, 30.10, screenshot: RX/TX Controls cut on the
// right). The stack's layout has no size constraint (see the constructor), so
// the scroll area keeps the container at the viewport width -- but a box layout
// still gives each applet at least its OWN minimum width. An applet that needs
// more than the viewport (260 px panel minus the 12 px scroll bar = 248) was
// laid out wider than the visible area and clipped on the right. Widen the
// panel instead, just enough for the widest open applet, and back to 260 when
// nothing needs more.
void AppletPanel::scheduleFitWidth()
{
    if (m_fitWidthPending)
        return;
    m_fitWidthPending = true;
    QTimer::singleShot(0, this, [this] {
        m_fitWidthPending = false;
        fitWidthToApplets();
    });
}

void AppletPanel::fitWidthToApplets()
{
    if (!m_scrollArea || !m_scrollArea->widget())
        return;
    const int vw = m_scrollArea->viewport()->width();
    if (vw <= 0)
        return;
    int need = 0;
    QWidget* widest = nullptr;
    const auto kids = m_scrollArea->widget()->findChildren<QWidget*>(
        QString(), Qt::FindDirectChildrenOnly);
    for (QWidget* w : kids) {
        if (w->isHidden())
            continue;
        const int n = std::max(w->minimumWidth(), w->minimumSizeHint().width());
        if (n > need) {
            need = n;
            widest = w;
        }
    }
    const int chrome = width() - vw;   // the scroll bar, when shown
    const int target = std::max(kPanelWidth, need + chrome);
    if (target == width())
        return;
    setFixedWidth(target);
    qInfo().noquote() << "AppletPanel: width" << target << "for"
                      << (widest ? QString::fromLatin1(widest->metaObject()->className())
                                       + QLatin1Char(' ') + widest->objectName()
                                 : QString())
                      << "needing" << need << "px, scroll bar" << chrome << "px";
}

// Build 894: the second panel's width, by the same rule as this panel's.
void AppletPanel::fitSecondWidth()
{
    if (!m_second || !m_scrollArea2 || !m_scrollArea2->widget())
        return;
    const int vw = m_scrollArea2->viewport()->width();
    if (vw <= 0)
        return;
    int need = 0;
    const auto kids = m_scrollArea2->widget()->findChildren<QWidget*>(
        QString(), Qt::FindDirectChildrenOnly);
    for (QWidget* w : kids) {
        if (w->isHidden())
            continue;
        need = std::max({need, w->minimumWidth(), w->minimumSizeHint().width()});
    }
    const int chrome = m_second->width() - vw;
    const int target = std::max(kPanelWidth, need + chrome);
    if (target != m_second->width())
        m_second->setFixedWidth(target);
}

bool AppletPanel::eventFilter(QObject* obj, QEvent* ev)
{
    if (m_scrollArea2 && ((obj == m_scrollArea2->viewport() && ev->type() == QEvent::Resize)
                          || (obj == m_scrollArea2->widget() && ev->type() == QEvent::LayoutRequest))) {
        QTimer::singleShot(0, this, [this] { fitSecondWidth(); });
    }
    if (m_vBar2 && obj == m_vBar2) {
        switch (ev->type()) {
        case QEvent::Enter:
        case QEvent::MouseButtonPress:
            m_vBar2->setProperty("active", true);
            m_vBar2->style()->unpolish(m_vBar2);
            m_vBar2->style()->polish(m_vBar2);
            break;
        case QEvent::Leave:
        case QEvent::MouseButtonRelease:
            m_vBar2->setProperty("active", false);
            m_vBar2->style()->unpolish(m_vBar2);
            m_vBar2->style()->polish(m_vBar2);
            break;
        default:
            break;
        }
    }
    if (m_scrollArea && ((obj == m_scrollArea->viewport() && ev->type() == QEvent::Resize)
                         || (obj == m_scrollArea->widget() && ev->type() == QEvent::LayoutRequest))) {
        scheduleFitWidth();
    }
    if (m_scrollArea && obj == m_scrollArea->viewport() && ev->type() == QEvent::Resize) {
        const int vw = m_scrollArea->viewport()->width();
        // Only while docked in this panel; floating or on the canvas it sizes freely.
        if (m_sMeterContainer && m_sMeterContainer->parentWidget() != m_meterColumn) {
            if (m_sMeterContainer->maximumWidth() != QWIDGETSIZE_MAX)
                m_sMeterContainer->setMaximumWidth(QWIDGETSIZE_MAX);
        } else if (m_sMeterContainer && vw > 0 && m_sMeterContainer->maximumWidth() != vw) {
            m_sMeterContainer->setMaximumWidth(vw);
            qInfo().noquote() << "AppletPanel: width" << width() << "viewport" << vw
                              << "S-Meter min" << m_sMeterContainer->minimumSizeHint().width()
                              << "window" << (window() ? window()->width() : -1)
                              << "screen" << (screen() ? screen()->availableGeometry().width() : -1);
        }
    }
    if (m_vBar && obj == m_vBar) {
        switch (ev->type()) {
        case QEvent::Enter:
        case QEvent::MouseButtonPress:
            if (m_scrollDimTimer) m_scrollDimTimer->stop();
            setScrollHandleActive(true);
            break;
        case QEvent::Leave:
        case QEvent::MouseButtonRelease:
            if (m_scrollDimTimer) m_scrollDimTimer->start();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(obj, ev);
}

void AppletPanel::setScrollHandleActive(bool active)
{
    auto* sb = m_vBar;   // build 734: the visible bar
    if (!sb) return;
    if (sb->property("active").toBool() == active) return;
    sb->setProperty("active", active);
    sb->style()->unpolish(sb);
    sb->style()->polish(sb);
}

// ── Button-bar (active + drawer + hidden) ──────────────────────────────────

void AppletPanel::registerBarButton(const QString& id, const QString& label,
                                    const QString& tooltip, QPushButton* btn,
                                    bool defaultOn)
{
    if (!btn) return;
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    btn->setFixedHeight(20);
    btn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(btn, &QWidget::customContextMenuRequested, this,
            [this](const QPoint&) { openFavoritesPicker(); });
    m_barButtons.append(BarButton{id, label, tooltip, btn,
                                  /*hardwareAvailable=*/true, defaultOn});
}

QStringList AppletPanel::defaultButtonOrder() const
{
    // First kFavoriteCount entries are the bar favourites; the rest follow
    // canonical registration order. IDs are persistence keys and differ from some
    // labels (WAVE→"WAV", PHNE→"PHN", TXDSP→"VUDU"). TUN/AMP/AG are omitted:
    // updateHardwareAvailability() adds them when the hardware appears, and the
    // user's Hidden choice is respected after that.
    QStringList out = {"VU", "PWR", "RX", "TX", "P/CW"};
    const QStringList rest = {
        "LCK", "EQ", "WAVE", "TXDSP",
        "CAT", "DAX", "TCI", "IQ", "DRM", "PROF", "SS", "CW", "PS", "DIV", "FM", "REC"
    };
    for (const auto& id : rest)
        if (!out.contains(id)) out.append(id);
    return out;
}

void AppletPanel::loadButtonLayout()
{
    m_buttonOrder.clear();
    m_hiddenButtons.clear();

    // New canonical key: ButtonBarLayout = {"order":[...], "hidden":[...]}.
    const QString rawLayout =
        AppSettings::instance().value("ButtonBarLayout").toString();
    if (!rawLayout.isEmpty()) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(rawLayout.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            for (const auto& v : obj.value("order").toArray())
                if (v.isString()) m_buttonOrder.append(v.toString());
            for (const auto& v : obj.value("hidden").toArray())
                if (v.isString()) m_hiddenButtons.insert(v.toString());
            // ANAN-100D port: the CW tile takes the MQTT button's place.
            if (!m_buttonOrder.contains(QStringLiteral("CW"))) {
                const int at = m_buttonOrder.indexOf(QStringLiteral("MQTT"));
                if (at >= 0)
                    m_buttonOrder[at] = QStringLiteral("CW");
                if (m_hiddenButtons.remove(QStringLiteral("MQTT")))
                    m_hiddenButtons.insert(QStringLiteral("CW"));
            }
            // ANAN fork build 858: the band applet takes the GHE button's place.
            if (!m_buttonOrder.contains(QStringLiteral("BAND"))) {
                const int at = m_buttonOrder.indexOf(QStringLiteral("GHE"));
                if (at >= 0)
                    m_buttonOrder[at] = QStringLiteral("BAND");
                if (m_hiddenButtons.remove(QStringLiteral("GHE")))
                    m_hiddenButtons.insert(QStringLiteral("BAND"));
            }
            return;
        }
    }

    // Migration: legacy ButtonBarFavorites (5-item array of canonical
    // favourite IDs) → ButtonBarLayout.  We adopt the saved favourites
    // as the head of the order list; applyBarLayout()'s sanitize pass
    // fills in the rest from defaultButtonOrder() and persists.
    const QString rawFavs =
        AppSettings::instance().value("ButtonBarFavorites").toString();
    if (!rawFavs.isEmpty()) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(rawFavs.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            for (const auto& v : doc.array())
                if (v.isString()) m_buttonOrder.append(v.toString());
        }
        AppSettings::instance().remove("ButtonBarFavorites");
        return;
    }

    // First launch — use defaults.
    m_buttonOrder = defaultButtonOrder();
}

void AppletPanel::saveButtonLayout()
{
    QJsonArray orderArr;
    for (const auto& id : m_buttonOrder) orderArr.append(id);
    // QSet has no guaranteed iteration order; the hidden list doesn't
    // need ordering since hidden buttons aren't displayed.
    QJsonArray hiddenArr;
    for (const auto& id : m_hiddenButtons) hiddenArr.append(id);
    QJsonObject obj;
    obj["order"] = orderArr;
    obj["hidden"] = hiddenArr;
    const QString json = QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact));
    AppSettings::instance().setValue("ButtonBarLayout", json);
    AppSettings::instance().save();
}

void AppletPanel::markHardwareConditional(const QString& id)
{
    // Mark a bar button as hardware-conditional: it defaults to invisible
    // in the bar and won't be auto-appended to Active by applyBarLayout()'s
    // sanitize pass.  When MainWindow later confirms the hardware is
    // present, updateHardwareAvailability() flips hardwareAvailable=true
    // and adds the button to Active.
    for (auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        bb.hardwareAvailable = false;
        if (bb.btn) bb.btn->hide();
        return;
    }
}

void AppletPanel::disableAppletForButton(const QString& id)
{
    for (const auto& bb : m_barButtons) {
        if (bb.id != id) continue;
        if (bb.btn && bb.btn->isChecked()) {
            // Triggers the existing toggled handler — sets
            // Applet_<id>=False and hides the container.  Works for
            // LCK/VU via their own handlers too.
            bb.btn->setChecked(false);
        }
        break;
    }
}

void AppletPanel::applyBarLayout()
{
    if (!m_favLayout || !m_drawerLayout || !m_drawerToggleBtn) return;

    // Batch all reparent + addWidget calls so Qt does a single layout
    // pass and style polish at the end.  Without this, ~19 individual
    // setParent() calls each trigger a cascading invalidation — visible
    // as a startup delay when MainWindow's hardware-presence setters
    // fire applyBarLayout() several times in a row.
    const bool favWasUpdating = m_favRow->updatesEnabled();
    const bool drawerWasUpdating = m_drawer->updatesEnabled();
    m_favRow->setUpdatesEnabled(false);
    m_drawer->setUpdatesEnabled(false);
    auto restoreUpdates = qScopeGuard([&] {
        m_favRow->setUpdatesEnabled(favWasUpdating);
        m_drawer->setUpdatesEnabled(drawerWasUpdating);
    });

    // Sanitize: drop unknown IDs from both lists, then append any
    // newly-registered buttons (e.g. a freshly added applet in a future
    // build) to the active list so they appear.
    {
        QSet<QString> registered;
        for (const auto& bb : m_barButtons) registered.insert(bb.id);

        QStringList validOrder;
        for (const auto& id : m_buttonOrder)
            if (registered.contains(id) && !validOrder.contains(id))
                validOrder.append(id);

        QSet<QString> validHidden;
        for (const auto& id : m_hiddenButtons)
            if (registered.contains(id)) validHidden.insert(id);

        // Buttons known to the build but missing from both lists →
        // default to Active (visible).  Skip hardware-conditional
        // buttons (TUN/AMP/AG/SS) until the corresponding device is
        // detected — updateHardwareAvailability() adds them on first
        // hardware-present transition.
        for (const auto& bb : m_barButtons) {
            if (validOrder.contains(bb.id) || validHidden.contains(bb.id)) continue;
            if (!bb.hardwareAvailable) continue;
            validOrder.append(bb.id);
        }

        if (validOrder != m_buttonOrder || validHidden != m_hiddenButtons) {
            m_buttonOrder = validOrder;
            m_hiddenButtons = validHidden;
            saveButtonLayout();
        }
    }

    auto detach = [](QLayout* layout, QWidget* widget) {
        if (!widget || !layout) return;
        layout->removeWidget(widget);
    };

    // Detach every registered bar button + the drawer toggle from
    // whichever container they're in.  They keep their parent (we
    // re-parent below) so signal connections survive.
    for (const auto& bb : m_barButtons) {
        if (auto* l = bb.btn->parentWidget() ? bb.btn->parentWidget()->layout() : nullptr)
            detach(l, bb.btn);
    }
    if (auto* l = m_drawerToggleBtn->parentWidget()
                      ? m_drawerToggleBtn->parentWidget()->layout()
                      : nullptr) {
        detach(l, m_drawerToggleBtn);
    }

    // Both the favorites strip and the drawer use the same column
    // count so cell widths match exactly across the two grids.
    constexpr int kCols = 6;

    auto findButton = [this](const QString& id) -> BarButton* {
        for (auto& bb : m_barButtons)
            if (bb.id == id) return &bb;
        return nullptr;
    };

    // Walk m_buttonOrder, placing each visible button first into the
    // favourites row (positions 0..kFavoriteCount-1) and then into the
    // drawer grid.  Hidden buttons and hardware-unavailable buttons get
    // parked + hidden — they consume no slot.
    int favSlot = 0;
    int drawerIdx = 0;
    for (const auto& id : m_buttonOrder) {
        BarButton* bb = findButton(id);
        if (!bb || !bb->btn) continue;

        const bool wantsVisible =
            bb->hardwareAvailable && !m_hiddenButtons.contains(bb->id);
        if (!wantsVisible) {
            bb->btn->setParent(m_drawer);
            bb->btn->hide();
            continue;
        }

        if (favSlot < kFavoriteCount) {
            bb->btn->setParent(m_favRow);
            m_favLayout->addWidget(bb->btn, 0, favSlot);
            bb->btn->setVisible(true);
            ++favSlot;
        } else {
            bb->btn->setParent(m_drawer);
            m_drawerLayout->addWidget(bb->btn, drawerIdx / kCols, drawerIdx % kCols);
            bb->btn->setVisible(true);
            ++drawerIdx;
        }
    }

    // User-hidden buttons (not in m_buttonOrder) — defensively park them.
    for (auto& bb : m_barButtons) {
        if (!m_hiddenButtons.contains(bb.id)) continue;
        bb.btn->setParent(m_drawer);
        bb.btn->hide();
    }

    // Equal-stretch on both grids so favourite cell width tracks drawer
    // cell width even when the favourites row isn't fully populated.
    for (int c = 0; c < kCols; ++c) {
        m_favLayout->setColumnStretch(c, 1);
        m_drawerLayout->setColumnStretch(c, 1);
    }

    // Drawer-toggle is always the last slot of the favorites row.
    m_drawerToggleBtn->setParent(m_favRow);
    m_favLayout->addWidget(m_drawerToggleBtn, 0, kCols - 1);
    m_drawerToggleBtn->show();
}

void AppletPanel::setDrawerOpen(bool open)
{
    if (!m_drawer || !m_drawerToggleBtn) return;
    m_drawer->setVisible(open);
    // Diagnostic (ANAN-100D port): name any applet that cannot shrink to the
    // viewport -- it would be the one still clipped on the right.
    QTimer::singleShot(0, this, [this] {
        if (!m_scrollArea || !m_scrollArea->widget())
            return;
        const int vw = m_scrollArea->viewport()->width();
        const auto kids = m_scrollArea->widget()->findChildren<QWidget*>(
            QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* w : kids) {
            if (!w->isVisible())
                continue;
            const int need = std::max(w->minimumWidth(), w->minimumSizeHint().width());
            if (need > vw)
                qWarning().noquote() << "AppletPanel:" << w->objectName()
                                     << w->metaObject()->className() << "needs" << need
                                     << "px, viewport" << vw;
        }
    });
    // Full-size triangle: ▼ closed, ▲ open
    m_drawerToggleBtn->setText(open
        ? QString::fromUtf8("\xe2\x96\xb2")
        : QString::fromUtf8("\xe2\x96\xbc"));
    AppSettings::instance().setValue(
        "ButtonBarDrawerOpen", open ? "True" : "False");
    AppSettings::instance().save();
}

void AppletPanel::openFavoritesPicker()
{
    // Lazy-construct + raise pattern per docs/style/dialog-patterns.md.
    // The dialog is non-modal, WA_DeleteOnClose'd, and frameless-aware
    // via its PersistentDialog base.  Subsequent right-clicks while the
    // picker is open just raise it.
    if (!m_favoritesPicker) {
        QList<FavoritesPickerDialog::Entry> entries;
        for (const auto& bb : m_barButtons)
            entries.append({bb.id, bb.label, bb.tooltip});

        const QStringList hiddenList(m_hiddenButtons.cbegin(),
                                     m_hiddenButtons.cend());

        auto* dlg = new FavoritesPickerDialog(
            entries, m_buttonOrder, hiddenList, kFavoriteCount, window());
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &FavoritesPickerDialog::layoutAccepted, this,
                [this](const QStringList& activeOrder,
                       const QStringList& hidden) {
                    const QSet<QString> newHidden(hidden.cbegin(),
                                                  hidden.cend());
                    // Newly-hidden buttons: disable their applets so a
                    // hidden tile doesn't keep occupying screen real
                    // estate after the user hides its toggle.
                    for (const auto& id : newHidden) {
                        if (m_hiddenButtons.contains(id)) continue;
                        disableAppletForButton(id);
                    }
                    m_buttonOrder = activeOrder;
                    m_hiddenButtons = newHidden;
                    saveButtonLayout();
                    applyBarLayout();
                });
        m_favoritesPicker = dlg;
    }
    m_favoritesPicker->show();
    m_favoritesPicker->raise();
    m_favoritesPicker->activateWindow();
}

// ANAN fork build 864: the detached-flag applets.
DetachedFlagApplet* AppletPanel::detachedFlagApplet(int sliceId) const
{
    return sliceId >= 0 && sliceId < kDetachedFlagCount ? m_detachedFlags[sliceId] : nullptr;
}

bool AppletPanel::isDetachedFlagShown(int sliceId) const
{
    if (sliceId < 0 || sliceId >= kDetachedFlagCount || !m_containerMgr)
        return false;
    const ContainerWidget* c = m_containerMgr->container(QStringLiteral("FLAG%1").arg(sliceId));
    return c && c->isContainerVisible();
}

void AppletPanel::showDetachedFlag(int sliceId)
{
    if (sliceId < 0 || sliceId >= kDetachedFlagCount)
        return;
    showClosableApplet(QStringLiteral("FLAG%1").arg(sliceId));
}

void AppletPanel::showClosableApplet(const QString& id)
{
    if (!m_containerMgr)
        return;
    ContainerWidget* c = m_containerMgr->container(id);
    if (!c)
        return;
    c->setContainerVisible(true);
    AppSettings::instance().setValue(QStringLiteral("Applet_%1").arg(id), "True");
    // Ready to use: its own window unless it already lives on a canvas.
    if (c->isPanelDocked())
        m_containerMgr->floatContainer(id);
    if (QWidget* w = c->window()) {
        // ANAN fork build 903: the FW updater opens wide (its rows of IP,
        // file and buttons are cramped at the side-panel width).
        if (id == QLatin1String("ODYFW") && w != window() && w->width() < 640)
            w->resize(640, qMax(w->height(), 560));
        w->show();
        w->raise();
        w->activateWindow();
    }
    m_containerMgr->saveState();
}

void AppletPanel::hideClosableApplet(const QString& id)
{
    if (!m_containerMgr)
        return;
    ContainerWidget* c = m_containerMgr->container(id);
    if (!c)
        return;
    if (c->isFloating())
        m_containerMgr->dockContainer(id);
    c->setContainerVisible(false);
    AppSettings::instance().setValue(QStringLiteral("Applet_%1").arg(id), "False");
    m_containerMgr->saveState();
}

bool AppletPanel::closableAppletShown(const QString& id) const
{
    if (!m_containerMgr)
        return false;
    const ContainerWidget* c = m_containerMgr->container(id);
    return c && c->isContainerVisible();
}

} // namespace AetherSDR
