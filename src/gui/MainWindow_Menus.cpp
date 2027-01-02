// MainWindow_Menus.cpp — menu-bar construction for MainWindow.
//
// Part of the #3351 monolith decomposition (Phase 1b). Holds buildMenuBar():
// every QMenu/QAction in the menu bar, their enable/disable wiring, and the
// inline lambdas they trigger (~70 connects).
//
// Contributors are recognised in the Contributor Logbook, which the About
// window links to.

#include "core/LogManager.h"
#include "MainWindow.h"
#include "models/CwDecodeSettings.h"
#include "AetherBuildIdentity.h"   // generated at build time (#5804)

#include "workspace/WorkspaceController.h"

#ifdef AETHER_ASR_ENABLED
#include "CopyAssistController.h"
#include "CopyAssistPanel.h"
#endif
#include "AetherialAudioStrip.h"
#include "AppletPanel.h"
#include "BandApplet.h"   // build 950
#include "SpectrumOverlayMenu.h"   // build 950
#include "models/BandSettings.h"   // build 950
#include "core/ForkName.h"
#ifdef HAVE_RADE
#include "RadeApplet.h"   // build 400
#endif
#include "DaxApplet.h"
#include "DocsLinks.h"
#include "ControlAvailabilityRegistry.h"
#include "PanadapterApplet.h"
#include "PanadapterStack.h"
#include "BandStackPanel.h"   // build 792
#include "RadioSetupDialog.h"
#include "TciApplet.h"
#include "ClientChainApplet.h"
#include "CwxPanel.h"
#include "DxClusterDialog.h"
#include "HelpDialog.h"
#include "MainWindowHelpers.h"
#include "MainWindowShortcutState.h"
#include "PersistentDialog.h"
#include "RC28MappingDialog.h"
#include "ShortcutDialog.h"
#include "RadioHealthDialog.h"
#include "SliceTroubleshootingDialog.h"
#include "SpectrumWidget.h"
#include "SupportDialog.h"
#include "TitleBar.h"
#include "SMeterWidget.h"
#include "RadioTabBar.h"
#include "UpdatesWindow.h"
#include "MidiMappingDialog.h"
#include "ProfileImportExportDialog.h"
#include "ProfileManagerDialog.h"
#include "SettingsBrowserDialog.h"
#include "ThemeEditorDialog.h"
#include "BandscopeDialog.h"
#include "WidebandMonitorDialog.h"
#include "HwDiagDialog.h"
#include "core/ForkBuild.h"
#include "TxBandDialog.h"
#include "TxApplet.h"
#include "PhoneCwApplet.h"   // build 1075: Appearance "Show VOX Settings" calls into the Mic applet
#include <QButtonGroup>   // build 844
#include "core/backends/anan/AnanUiState.h"   // build 1018
#include <QComboBox>      // build 844
#include "UlanziDialMapperDialog.h"
#include "VfoWidget.h"
#include "WaveformsDialog.h"
#include "WhatsNewDialog.h"
#include "WindowShowState.h"
#include "core/UpdateChecker.h"
#include "core/AppSettings.h"
#include "core/SpotModeResolver.h"
#include "core/ThemeManager.h"
#include "BrandMark.h"
#include "CanonWindow.h"
#include "core/TxKeyingMarker.h"
#include "models/BandPlanManager.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QActionGroup>
#include <QColorDialog>
#include <QIcon>
#include <QPixmap>
#include <QToolButton>
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QStandardPaths>
#include "core/SettingsArchive.h"
#include "FramelessMessageBox.h"
#include <QColor>
#include <QCoreApplication>
#include <QCheckBox>
#include <QGroupBox>
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStatusBar>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QMenuBar>
#include <QPointer>
#include <QGridLayout>
#include <QFontMetricsF>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QShortcut>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QAction>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QList>
#include <QVariant>
#include <QWidgetAction>

#include <algorithm>
#include <functional>
#include <memory>
#include <cmath>
#include <utility>

namespace AetherSDR {

// Build 402: see core/ForkName.h.
QString forkDisplayName() { return QStringLiteral("Aether ugly fork"); }
QString forkDisplayVersion() { return QStringLiteral("Aether ugly fork %1").arg(AETHER_FORK_BUILD); }

namespace {

// "AetherSDR" at display size, centred: BrandMark's wordmark, without the
// mark, which the About window shows larger above it.
class AboutWordmark : public QWidget {
public:
    explicit AboutWordmark(QWidget* parent = nullptr) : QWidget(parent)
    {
        setAccessibleName(QStringLiteral("AetherSDR"));
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override
    {
        const QFontMetricsF fm(wordFont());
        return QSize(int(BrandMark::wordmarkWidth(wordFont())) + 8, int(fm.height()) + 4);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        const QFont f = wordFont();
        const QFontMetricsF fm(f);
        BrandMark::paintWordmark(p, this, f, (width() - BrandMark::wordmarkWidth(f)) / 2.0,
                                 (height() + fm.capHeight()) / 2.0, height());
    }

private:
    QFont wordFont() const
    {
        QFont f = font();
        f.setPixelSize(26);
        f.setWeight(QFont::Bold);
        f.setLetterSpacing(QFont::PercentageSpacing, 98);
        return f;
    }
};

QWidget* windowMenuTarget(QWidget* primaryWindow,
                          const QList<WindowMenuEntry>& entries)
{
    QWidget* activeWindow = QApplication::activeWindow();
    const bool activeIsListed = std::any_of(
        entries.cbegin(), entries.cend(), [activeWindow](const WindowMenuEntry& entry) {
            return entry.window == activeWindow;
        });
    return activeIsListed ? activeWindow : primaryWindow;
}

void toggleWindowMaximized(QWidget* window)
{
    if (!window) {
        return;
    }
    Qt::WindowStates state = window->windowState() & ~Qt::WindowMinimized;
    state.setFlag(Qt::WindowMaximized, !state.testFlag(Qt::WindowMaximized));
    window->setWindowState(state);
    window->show();
    window->raise();
    window->activateWindow();
}

void toggleWindowFullScreen(QWidget* window)
{
    if (!window) {
        return;
    }
    Qt::WindowStates state = window->windowState() & ~Qt::WindowMinimized;
    state.setFlag(Qt::WindowFullScreen,
                  !state.testFlag(Qt::WindowFullScreen));
    window->setWindowState(state);
    window->show();
    window->raise();
    window->activateWindow();
}

QString menuActionText(const QString& label, const QString& shortcut)
{
    return shortcut.isEmpty()
        ? label
        : QStringLiteral("%1\t%2").arg(label, shortcut);
}

void populateWindowMenu(QMenu* menu, QWidget* primaryWindow,
                        const QString& minimizeShortcut,
                        const QString& fullScreenShortcut)
{
    menu->clear();

    const QList<WindowMenuEntry> entries = windowInventory(primaryWindow);
    QWidget* target = windowMenuTarget(primaryWindow, entries);
    QPointer<QWidget> guardedTarget(target);

    QAction* minimize = menu->addAction(menuActionText(
        QObject::tr("Minimize"), minimizeShortcut));
    minimize->setObjectName(QStringLiteral("windowMenuMinimize"));
    minimize->setMenuRole(QAction::NoRole);
    minimize->setEnabled(target != nullptr);
    QObject::connect(minimize, &QAction::triggered, menu, [guardedTarget] {
        if (guardedTarget) {
            guardedTarget->showMinimized();
        }
    });

#ifdef Q_OS_MACOS
    const QString maximizeLabel = QObject::tr("Zoom");
#else
    const QString maximizeLabel = target && target->isMaximized()
        ? QObject::tr("Restore")
        : QObject::tr("Maximize");
#endif
    QAction* maximize = menu->addAction(maximizeLabel);
    maximize->setObjectName(QStringLiteral("windowMenuMaximize"));
    maximize->setMenuRole(QAction::NoRole);
    maximize->setEnabled(target != nullptr && !target->isFullScreen());
    QObject::connect(maximize, &QAction::triggered, menu, [guardedTarget] {
        toggleWindowMaximized(guardedTarget);
    });

    const bool fullScreen = target && target->isFullScreen();
    const QString fullScreenLabel = fullScreen
        ? QObject::tr("Exit Full Screen")
        : QObject::tr("Enter Full Screen");
    QAction* fullScreenAction = menu->addAction(menuActionText(
        fullScreenLabel, fullScreenShortcut));
    fullScreenAction->setObjectName(QStringLiteral("windowMenuFullScreen"));
    fullScreenAction->setMenuRole(QAction::NoRole);
    fullScreenAction->setEnabled(target != nullptr);
    QObject::connect(fullScreenAction, &QAction::triggered, menu, [guardedTarget] {
        toggleWindowFullScreen(guardedTarget);
    });

    menu->addSeparator();

    QAction* bringAll = menu->addAction(QObject::tr("Bring All to Front"));
    bringAll->setObjectName(QStringLiteral("windowMenuBringAllToFront"));
    bringAll->setMenuRole(QAction::NoRole);
    bringAll->setEnabled(!entries.isEmpty());

    QList<QPointer<QWidget>> guardedWindows;
    guardedWindows.reserve(entries.size());
    for (const WindowMenuEntry& entry : entries) {
        guardedWindows.append(QPointer<QWidget>(entry.window));
    }
    QObject::connect(bringAll, &QAction::triggered, menu,
                     [guardedWindows, guardedTarget] {
        // Raise every other window first, then restore the window that was
        // active when the menu opened so Bring All preserves the operator's
        // working window at the top of the application's stack.
        for (const QPointer<QWidget>& window : guardedWindows) {
            if (window && window != guardedTarget) {
                showAndRaiseWindow(window);
            }
        }
        if (guardedTarget) {
            showAndRaiseWindow(guardedTarget);
        }
    });

    menu->addSeparator();

    for (const WindowMenuEntry& entry : entries) {
        QAction* action = menu->addAction(entry.menuText);
        action->setObjectName(QStringLiteral("windowMenuWindow"));
        action->setMenuRole(QAction::NoRole);
        action->setCheckable(true);
        // Use the same resolved target as the standard window actions.  Some
        // platforms temporarily report no active QWidget while the native
        // menu bar owns focus; in that interval isActiveWindow() would leave
        // every entry unchecked even though Minimize/Zoom still target one.
        action->setChecked(entry.window == target);
        action->setStatusTip(QObject::tr("Bring %1 to the foreground")
                                 .arg(entry.title));
        QPointer<QWidget> guardedWindow(entry.window);
        QObject::connect(action, &QAction::triggered, menu, [guardedWindow] {
            showAndRaiseWindow(guardedWindow);
        });
    }
}
} // namespace

void MainWindow::minimizeActiveApplicationWindow()
{
    QWidget* target = windowMenuTarget(this, windowInventory(this));
    if (target) {
        target->showMinimized();
    }
}

void MainWindow::toggleActiveApplicationWindowFullScreen()
{
    toggleWindowFullScreen(windowMenuTarget(this, windowInventory(this)));
}

// ANAN fork build 790/792: the body of View > Band Plan > Colors... A free
// function (no MainWindow `this` in reach of the nested lambdas: MSVC C3493).
static void buildBandPlanColorsDialog(PersistentDialog* dlg, BandPlanManager* mgr)
{
    dlg->setMinimumWidth(460);
    auto* root = new QVBoxLayout(dlg->bodyWidget());
    root->setSpacing(8);
    auto* title = new QLabel(dlg);
    root->addWidget(title);
    auto* rowsHost = new QWidget(dlg);
    root->addWidget(rowsHost, 1);
    auto* hint = new QLabel(QStringLiteral(
        "Click a color to change it. The colors are kept for each band plan "
        "and apply to the spectrum band strip and the quick-memory buttons."), dlg);
    hint->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        hint, "QLabel { color: {{color.text.label}}; font-size: 10px; }");
    root->addWidget(hint);
    auto* bottom = new QHBoxLayout;
    auto* resetAll = new QPushButton(QStringLiteral("Reset All"), dlg);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"), dlg);
    bottom->addWidget(resetAll);
    bottom->addStretch(1);
    bottom->addWidget(closeBtn);
    root->addLayout(bottom);
    QObject::connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::close);

    auto swatch = [](const QColor& c) {
        QPixmap pm(44, 18);
        pm.fill(c);
        QPainter pt(&pm);
        pt.setPen(QColor(0, 0, 0, 160));
        pt.drawRect(pm.rect().adjusted(0, 0, -1, -1));
        pt.end();
        return QIcon(pm);
    };
    // Rebuilt on every change (and when another plan is chosen meanwhile).
    auto rebuild = std::make_shared<std::function<void()>>();
    // The function holds itself only weakly (no cycle); the strong
    // references live in the dialog's connections and die with it.
    *rebuild = [dlg, rowsHost, title, mgr, swatch,
                weak = std::weak_ptr<std::function<void()>>(rebuild)] {
        const auto self = weak.lock();
        if (!self)
            return;
        if (auto* old = rowsHost->layout()) {
            while (QLayoutItem* it = old->takeAt(0)) {
                if (QWidget* w = it->widget()) {
                    w->hide();
                    w->deleteLater();   // may be the button being clicked
                }
                delete it;
            }
            delete old;
        }
        title->setText(QStringLiteral("Band plan: <b>%1</b>").arg(mgr->activePlanName().toHtmlEscaped()));
        auto* grid = new QGridLayout(rowsHost);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(4);
        grid->setColumnStretch(1, 1);
        auto addRow = [rowsHost, grid, swatch, dlg, self](int row, const QColor& cur, bool changed, const QString& text,
                          std::function<void(const QColor&)> set, const QColor& def) {
            auto* pick = new QToolButton(rowsHost);
            pick->setIcon(swatch(cur));
            pick->setIconSize(QSize(44, 18));
            pick->setToolTip(QStringLiteral("%1 (original %2)").arg(cur.name(), def.name()));
            auto* lbl = new QLabel(text, rowsHost);
            lbl->setWordWrap(true);
            auto* reset = new QToolButton(rowsHost);
            reset->setText(QStringLiteral("Reset"));
            reset->setEnabled(changed);
            grid->addWidget(pick, row, 0, Qt::AlignTop);
            grid->addWidget(lbl, row, 1);
            grid->addWidget(reset, row, 2, Qt::AlignTop);
            QObject::connect(pick, &QToolButton::clicked, dlg, [dlg, cur, set, self] {
                const QPointer<PersistentDialog> guard(dlg);
                const QColor c = QColorDialog::getColor(cur, dlg, QStringLiteral("Band Plan Color"));
                if (!guard || !c.isValid())
                    return;
                set(c);
                (*self)();
            });
            QObject::connect(reset, &QToolButton::clicked, dlg, [set, self] {
                set(QColor());
                (*self)();
            });
        };
        int row = 0;
        for (const auto& g : mgr->colorGroups()) {
            const QColor orig = g.original;
            addRow(row++, g.current, g.current != g.original, g.labels.join(QStringLiteral(", ")),
                   [mgr, orig](const QColor& c) { mgr->setColorOverride(orig, c); }, orig);
        }
        const QColor oop = mgr->outOfPlanColor();
        addRow(row++, oop, oop != BandPlanManager::defaultOutOfPlanColor(),
               QStringLiteral("Outside the band plan (quick-memory buttons)"),
               [mgr](const QColor& c) { mgr->setOutOfPlanColor(c); },
               BandPlanManager::defaultOutOfPlanColor());
    };
    QObject::connect(resetAll, &QPushButton::clicked, dlg, [mgr, rebuild] {
        mgr->resetColorOverrides();
        mgr->setOutOfPlanColor(QColor());
        (*rebuild)();
    });
    QObject::connect(mgr, &BandPlanManager::planChanged, dlg, [rebuild] { (*rebuild)(); });
    (*rebuild)();
}

void MainWindow::buildMenuBar()
{
    // ANAN-100D port (operator, 31.10): no File menu -- connecting is in the
    // network settings and on the radio's tab, updates are AetherSDR's, and
    // Quit is the window's close button (Ctrl+Q kept below). The menu is
    // built but never added to the menu bar, so the code that refers to its
    // actions keeps working.
    auto* fileMenu = new QMenu(QStringLiteral("&File"), this);

    auto* chooseRadio = fileMenu->addAction("Connect to Radio");
    chooseRadio->setMenuRole(QAction::NoRole);
    connect(chooseRadio, &QAction::triggered, this, [this] {
        toggleConnectionDialog();
    });

    auto* disconnectRadio = fileMenu->addAction("Disconnect");
    disconnectRadio->setMenuRole(QAction::NoRole);
    connect(disconnectRadio, &QAction::triggered,
            this, &MainWindow::disconnectFromRadioByUser);

    connect(fileMenu, &QMenu::aboutToShow, this,
            [this, disconnectRadio] {
        // ANAN-100D port: also while searching / connecting automatically,
        // so the operator can stop the automatic connect.
        disconnectRadio->setEnabled(m_radioModel.isConnected() || !m_userDisconnected);
    });

    auto* waveformsAct = new QAction("Waveforms...", this);
    m_waveformsAction = waveformsAct;   // hidden by applyCapabilitiesToUi()
                                       // on a radio with no installable waveforms
    waveformsAct->setMenuRole(QAction::NoRole);
    connect(waveformsAct, &QAction::triggered, this, [this] {
        // A CanonWindow (style guide, RFC #6226): it isn't a persistent
        // dialog, so it's created or raised directly, like About.
        if (!m_waveformsDialog) {
            auto* dlg = new WaveformsDialog(&m_radioModel, this);
            dlg->setAttribute(Qt::WA_DeleteOnClose);
            m_waveformsDialog = dlg;
        }
        m_waveformsDialog->show();
        m_waveformsDialog->raise();
        m_waveformsDialog->activateWindow();
    });

    auto* updateAct = fileMenu->addAction("Update...");
    updateAct->setMenuRole(QAction::NoRole);
    updateAct->setStatusTip(QStringLiteral(
        "See whether a newer AetherSDR is available, what is in it, and get it"));
    connect(updateAct, &QAction::triggered, this, [this] { showUpdatesWindow(false); });

    fileMenu->addSeparator();
    auto* quitAct = fileMenu->addAction("&Quit");
    quitAct->setShortcut(QKeySequence::Quit);
    addAction(quitAct);   // Ctrl+Q stays with the window, not the hidden menu
    quitAct->setMenuRole(QAction::QuitRole);
    connect(quitAct, &QAction::triggered, this, [this]() {
        if (m_panStack) {
            m_panStack->setShuttingDown(true);
        }
        close();
    });

    // ── Settings menu ──────────────────────────────────────────────────────
    auto* settingsMenu = menuBar()->addMenu("&Settings");
    // QMenu shows per-action tooltips only when the menu opts in, and a
    // submenu's menuAction() renders on the PARENT, so opt in here too. Needed
    // for the "Not supported by this radio" reasons on greyed entries (#5546).
    // Entries without an explicit tooltip stay silent, so this costs nothing.
    settingsMenu->setToolTipsVisible(true);

    auto* radioSetup = settingsMenu->addAction("Radio Setup...");
    radioSetup->setMenuRole(QAction::PreferencesRole);  // macOS: appears in app menu as Preferences (#883, #1013)
    connect(radioSetup, &QAction::triggered, this, [this] {
        openRadioSetupPage();
    });

    // The keyer-source chooser is otherwise only on the DVK indicator's
    // right-click, which no keyboard or screen-reader operator can reach
    // (docs/a11y.md: every interactive widget needs a non-mouse activation
    // path). Same menu, same handler.
    auto* voiceKeyerSourceAct = settingsMenu->addAction("Voice Keyer Source...");
    connect(voiceKeyerSourceAct, &QAction::triggered, this, [this] {
        showVoiceKeyerSourceMenu(voiceKeyerSourceMenuAnchor());
    });

    // Every controller's settings in one submenu, so the Settings menu does
    // not grow by one entry per supported device.
    auto* controllersMenu = settingsMenu->addMenu("Controllers");
    controllersMenu->setToolTipsVisible(true);

    auto* ctr2Action = controllersMenu->addAction("CTR2...");
    ctr2Action->setMenuRole(QAction::NoRole);
    ctr2Action->setToolTip(tr("Relay a CTR2-Max or AetherKnob to the radio, and install "
                              "AetherCTR2 on a CTR2-Max"));
    connect(ctr2Action, &QAction::triggered, this, &MainWindow::showCtr2Window);

    auto* flexControlAction = controllersMenu->addAction("AetherControl...");
    m_aetherControlAction = flexControlAction;
    flexControlAction->setVisible(true); // host controller, independent of radio capabilities
    flexControlAction->setMenuRole(QAction::NoRole);
    connect(flexControlAction, &QAction::triggered,
            this, &MainWindow::showFlexControlDialog);

#ifdef HAVE_SERIALPORT
    // Primary discoverability entry for #4940 — a Settings-menu shortcut
    // straight to the FlexControl Tuning Knob group, for the user who
    // browses Settings looking for it rather than opening AetherControl...
    // first. Guarded the same as the Serial & Controllers page itself
    // (RadioSetupDialog.cpp) and the AetherControl "Settings…" button
    // (MainWindow_Controllers.cpp) that offers the same deep-link from
    // inside the controller window.
    auto* flexControlKnobAction = controllersMenu->addAction("FlexControl Knob && Buttons...");
    m_flexControlKnobAction = flexControlKnobAction;
    flexControlKnobAction->setVisible(true); // host serial device, never gated (#5778)
    flexControlKnobAction->setMenuRole(QAction::NoRole);
    connect(flexControlKnobAction, &QAction::triggered, this, [this] {
        if (RadioSetupDialog* dlg = openRadioSetupPage())
            dlg->revealFlexControlSettings();
    });
#endif

    auto* networkAction = new QAction("Network Diagnostics...", this);
    networkAction->setMenuRole(QAction::NoRole);
    connect(networkAction, &QAction::triggered, this, [this] {
        showNetworkDiagnosticsDialog();
    });

    auto* receiveSyncMenu = settingsMenu->addMenu("Receive Sync");
    // ANAN-100D port: Receive Sync aligned a Flex slice with its KiwiSDR replica.
    // KiwiSDR is removed, so the menu is hidden; delete it in the K2 pass.
    receiveSyncMenu->menuAction()->setVisible(false);
    auto* receiveSyncEnabledAct =
        receiveSyncMenu->addAction("Sync Kiwi Audio && Display");
    receiveSyncEnabledAct->setCheckable(true);
    receiveSyncEnabledAct->setChecked(receivePresentationSettings().enabled);

    auto* receiveSyncModeGroup = new QActionGroup(receiveSyncMenu);
    receiveSyncModeGroup->setExclusive(true);
    auto* receiveSyncManualAct = receiveSyncMenu->addAction("Manual Offset");
    receiveSyncManualAct->setCheckable(true);
    receiveSyncModeGroup->addAction(receiveSyncManualAct);
    auto* receiveSyncAutoAct = receiveSyncMenu->addAction("Auto Assist");
    receiveSyncAutoAct->setCheckable(true);
    receiveSyncModeGroup->addAction(receiveSyncAutoAct);
    receiveSyncMenu->addSeparator();

    auto* receiveSyncOffsetLabel = receiveSyncMenu->addAction(QString());
    receiveSyncOffsetLabel->setEnabled(false);
    auto* receiveSyncOffsetMinus =
        receiveSyncMenu->addAction("Delay KiwiSDR 50 ms");
    auto* receiveSyncOffsetPlus =
        receiveSyncMenu->addAction("Delay Flex 50 ms");
    auto* receiveSyncOffsetReset = receiveSyncMenu->addAction("Reset Offset");
    receiveSyncMenu->addSeparator();

    auto* receiveSyncLatencyMenu = receiveSyncMenu->addMenu("Latency");
    auto* receiveSyncLatencyGroup = new QActionGroup(receiveSyncLatencyMenu);
    receiveSyncLatencyGroup->setExclusive(true);
    auto* receiveSyncLatencyNormal =
        receiveSyncLatencyMenu->addAction("Normal (360 ms)");
    receiveSyncLatencyNormal->setCheckable(true);
    receiveSyncLatencyGroup->addAction(receiveSyncLatencyNormal);
    auto* receiveSyncLatencyStable =
        receiveSyncLatencyMenu->addAction("More Stable (520 ms)");
    receiveSyncLatencyStable->setCheckable(true);
    receiveSyncLatencyGroup->addAction(receiveSyncLatencyStable);
    auto* receiveSyncLatencyHigh =
        receiveSyncLatencyMenu->addAction("High Jitter (1000 ms)");
    receiveSyncLatencyHigh->setCheckable(true);
    receiveSyncLatencyGroup->addAction(receiveSyncLatencyHigh);
    receiveSyncMenu->addSeparator();
    auto* receiveSyncStatusLabel = receiveSyncMenu->addAction(QString());
    receiveSyncStatusLabel->setEnabled(false);

    auto refreshReceiveSyncMenu = [this, receiveSyncEnabledAct,
                                   receiveSyncManualAct, receiveSyncAutoAct,
                                   receiveSyncOffsetLabel,
                                   receiveSyncLatencyNormal,
                                   receiveSyncLatencyStable,
                                   receiveSyncLatencyHigh,
                                   receiveSyncStatusLabel]() {
        const ReceivePresentationSettings settings =
            receivePresentationSettings();
        const ReceiveDelayBreakdown delays =
            receivePresentationDelayBreakdown();
        receiveSyncEnabledAct->setChecked(settings.enabled);
        receiveSyncManualAct->setChecked(settings.mode == ReceiveSyncMode::Manual);
        receiveSyncAutoAct->setChecked(settings.mode == ReceiveSyncMode::AutoAssist);
        receiveSyncOffsetLabel->setText(
            QStringLiteral("Offset: %1%2 ms")
                .arg(settings.manualOffsetMs >= 0 ? QStringLiteral("+")
                                                  : QString())
                .arg(settings.manualOffsetMs));
        receiveSyncLatencyNormal->setChecked(settings.baseLatencyMs == 360);
        receiveSyncLatencyStable->setChecked(settings.baseLatencyMs == 520);
        receiveSyncLatencyHigh->setChecked(settings.baseLatencyMs == 1000);
        QString status = QStringLiteral("Off");
        switch (delays.status) {
        case ReceiveSyncStatus::Off:
            status = QStringLiteral("Off");
            break;
        case ReceiveSyncStatus::Manual:
            status = QStringLiteral("Manual");
            break;
        case ReceiveSyncStatus::Searching:
            status = QStringLiteral("Searching");
            break;
        case ReceiveSyncStatus::Holding:
            status = QStringLiteral("Coasting");
            break;
        case ReceiveSyncStatus::Locked:
            status = QStringLiteral("Locked");
            break;
        case ReceiveSyncStatus::LowConfidence:
            status = QStringLiteral("Low confidence");
            break;
        }
        QString statusText =
            QStringLiteral("Status: %1, Flex %2 ms, KiwiSDR %3 ms")
                .arg(status)
                .arg(delays.flexDelayMs)
                .arg(delays.kiwiDelayMs);
        if (settings.mode == ReceiveSyncMode::AutoAssist
            && settings.autoEstimate.valid) {
            statusText += QStringLiteral(", est %1%2 ms, conf %3%, drift %4%5 ppm")
                              .arg(settings.autoEstimate.offsetMs >= 0
                                       ? QStringLiteral("+")
                                       : QString())
                              .arg(settings.autoEstimate.offsetMs)
                              .arg(static_cast<int>(std::lround(
                                  settings.autoEstimate.confidence * 100.0f)))
                              .arg(settings.autoEstimate.driftPpm >= 0
                                       ? QStringLiteral("+")
                                       : QString())
                              .arg(settings.autoEstimate.driftPpm);
        }
        receiveSyncStatusLabel->setText(statusText);
    };
    refreshReceiveSyncMenu();
    connect(receiveSyncMenu, &QMenu::aboutToShow, this, refreshReceiveSyncMenu);

    connect(receiveSyncEnabledAct, &QAction::toggled, this,
            [this, refreshReceiveSyncMenu](bool enabled) {
        setReceivePresentationSyncEnabled(enabled);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncManualAct, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        setReceivePresentationSyncMode(ReceiveSyncMode::Manual);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncAutoAct, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        setReceivePresentationSyncMode(ReceiveSyncMode::AutoAssist);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncOffsetMinus, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        adjustReceivePresentationManualOffsetMs(-50);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncOffsetPlus, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        adjustReceivePresentationManualOffsetMs(50);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncOffsetReset, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        resetReceivePresentationManualOffset();
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncLatencyNormal, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        setReceivePresentationLatencyMs(360);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncLatencyStable, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        setReceivePresentationLatencyMs(520);
        refreshReceiveSyncMenu();
    });
    connect(receiveSyncLatencyHigh, &QAction::triggered, this,
            [this, refreshReceiveSyncMenu]() {
        setReceivePresentationLatencyMs(1000);
        refreshReceiveSyncMenu();
    });
#ifdef HAVE_MQTT
    auto* mqttAction = settingsMenu->addAction("MQTT...");
    mqttAction->setMenuRole(QAction::NoRole);
    connect(mqttAction, &QAction::triggered,
            this, &MainWindow::showMqttSettingsDialog);
#endif
    auto* memoryAction = new QAction("Memory...", this);
    connect(memoryAction, &QAction::triggered, this, [this] {
        showMemoryDialog();
    });
    auto* netSchedulerAction = new QAction("Net Scheduler...", this);
    connect(netSchedulerAction, &QAction::triggered, this, [this] {
        showNetSchedulerDialog();
    });
#ifdef HAVE_MIDI
    auto* midiAction = controllersMenu->addAction("MIDI Mapping...");
    connect(midiAction, &QAction::triggered, this, [this] {
        showOrRaisePersistent(m_midiDialog, m_midiControl);
    });
#endif
#ifdef HAVE_HIDAPI
    auto* rc28Action = controllersMenu->addAction("Icom RC-28 Remote Encoder...");
    connect(rc28Action, &QAction::triggered, this, [this] {
        // A canon dialog, so not showOrRaisePersistent(): that applies View →
        // Frameless Window, which a CanonWindow does not follow.
        if (!m_rc28MappingDialog) {
            auto* dlg = new RC28MappingDialog(m_hidEncoder, this);
            dlg->setAttribute(Qt::WA_DeleteOnClose);
            m_rc28MappingDialog = dlg;
            connect(m_rc28MappingDialog, &RC28MappingDialog::mappingFieldChanged,
                    this, [this](const QString& field, const QString& value) {
                if (field == "f1Hold" || field == "f2Hold") {
                    m_hidFastTune = false;
                    m_hidFineTune = false;
                    updateRC28Leds();
                } else if (field == "sensitivity") {
                    m_hidSensitivity = value.toInt();
                    if (m_hidSensitivity < 1) m_hidSensitivity = 1;
                    m_hidPulseAccum = 0;
                } else if (field == "autoSnap") {
                    m_hidAutoSnap = (value == "True");
                    if (!m_hidAutoSnap && m_hidSnapTimer)
                        m_hidSnapTimer->stop();
                }
            });
        }
        m_rc28MappingDialog->show();
        m_rc28MappingDialog->raise();
        m_rc28MappingDialog->activateWindow();
    });
#endif
    auto* ulanziAction = controllersMenu->addAction("Ulanzi Dial Mapping...");
    connect(ulanziAction, &QAction::triggered, this, [this] {
#ifdef HAVE_MIDI
        MidiControlManager* midi = m_midiControl;
#else
        MidiControlManager* midi = nullptr;
#endif
        showOrRaisePersistent(m_ulanziMapperDialog, m_dialBackend,
                              &m_shortcutManager, midi);
    });
    settingsMenu->addSeparator();
    auto* usbCablesAction = settingsMenu->addAction("USB Cables...");
    connect(usbCablesAction, &QAction::triggered, this, [this] {
        openRadioSetupPage(QStringLiteral("USB Cables"));
    });
    usbCablesAction->setVisible(false);   // ANAN-100D port: Flex USB cables (operator, 31.10)
    settingsMenu->addSeparator();

    m_keyboardShortcutsEnabled = AppSettings::instance()
        .value("KeyboardShortcutsEnabled", "False").toString() == "True";
    auto* kbAct = settingsMenu->addAction("Keyboard Shortcuts");
    kbAct->setCheckable(true);
    kbAct->setChecked(m_keyboardShortcutsEnabled);
    connect(kbAct, &QAction::toggled, this, [this](bool on) {
        m_keyboardShortcutsEnabled = on;
        s_keyboardShortcutsEnabled = on;
        syncOperatingShortcutsEnabled();
        AppSettings::instance().setValue("KeyboardShortcutsEnabled", on ? "True" : "False");
        AppSettings::instance().save();
    });
    auto* configShortcutsAct = settingsMenu->addAction("Configure Shortcuts...");
    configShortcutsAct->setMenuRole(QAction::NoRole);
    connect(configShortcutsAct, &QAction::triggered, this, [this] {
        ShortcutDialog dlg(&m_shortcutManager, this);
        dlg.exec();
        m_shortcutManager.rebuildShortcuts(this, shortcutGuard);
    });
    settingsMenu->addSeparator();

    auto* spotsAction = settingsMenu->addAction("SpotHub...");
    connect(spotsAction, &QAction::triggered, this, [this] {
        // A canon workspace window: created directly rather than through
        // showOrRaisePersistent(), which would apply View → Frameless Window.
        const bool wasFresh = !m_spotHubDialog;
        if (wasFresh) {
            auto* hub = new DxClusterDialog(m_dxCluster, m_rbnClient, m_wsjtxClient,
                                            m_spotCollectorClient, m_potaClient, m_eibiClient,
                                            m_n1mmSpotClient,
#ifdef HAVE_WEBSOCKETS
                                            m_freedvClient,
#endif
                                            &m_radioModel, &m_dxccProvider, this);
            hub->setAttribute(Qt::WA_DeleteOnClose);
            m_spotHubDialog = hub;
        }
        m_spotHubDialog->show();
        m_spotHubDialog->raise();
        m_spotHubDialog->activateWindow();
#ifdef HAVE_WEBSOCKETS
        // Every open, not just the first: this dialog is a persistent
        // singleton, so without this the field would only ever show
        // whatever FreeDvMyMessage was at first construction, silently
        // reverting anything sent from the FreeDV Reporter panel since
        // (#4231 review).
        if (m_spotHubDialog)
            m_spotHubDialog->reloadFreedvMessage();
#endif
        if (!wasFresh || !m_spotHubDialog) return;
        auto* dlg = m_spotHubDialog.data();
        dlg->setTotalSpots(m_radioModel.spotModel().spots().size());
        // Live preview: refresh spots on every display settings change
        auto refreshSpots = [this]() {
            auto& s = AppSettings::instance();
            bool on       = s.value("IsSpotsEnabled", "True").toString() == "True";
            int fontSize  = s.value("SpotFontSize", "16").toInt();
            int levels    = s.value("SpotsMaxLevel", "3").toInt();
            int position  = s.value("SpotsStartingHeightPercentage", "50").toInt();
            bool override = s.value("IsSpotsOverrideColorsEnabled", "False").toString() == "True";
            QColor spotColor(s.value("SpotsOverrideColor", "#FFFF00").toString());
            QColor bgColor(s.value("SpotsOverrideBgColor", "#000000").toString());
            int bgOpacity = s.value("SpotsBackgroundOpacity", 48).toInt();
            for (auto* a : m_panStack->allApplets()) {
                auto* sw = a->spectrumWidget();
                sw->setShowSpots(on);
                sw->setSpotFontSize(fontSize);
                sw->setSpotMaxLevels(levels);
                sw->setSpotStartPct(position);
                sw->setSpotAutoLevels(s.value("AnanSpotsAutoLevels", "False").toString() == "True");
                sw->setSpotOverrideColors(override);
                sw->setSpotOverrideBg(s.value("IsSpotsOverrideBackgroundColorsEnabled", "True").toString() == "True");
                sw->setSpotColor(spotColor);
                sw->setSpotBgColor(bgColor);
                sw->setSpotBgOpacity(bgOpacity);
                sw->setSpotShowLines(s.value("IsSpotsLinesEnabled", "True").toString() == "True");
                sw->setKiwiDxSpotsEnabled(s.value("ShowKiwiDxSpots", "False").toString() == "True");
                sw->setSHistorySnapToStep(
                    s.value("SHistorySnapToStep", "False").toString() == "True");
            }
            // Rebuild markers so source-level visibility changes, such as the
            // Memories feed toggle, apply immediately without mutating the cache.
            m_radioModel.spotModel().refresh();
        };
        connect(dlg, &DxClusterDialog::settingsChanged, this, [this, refreshSpots] {
            refreshSpots();
            if (m_eibiClient) {
                QMetaObject::invokeMethod(m_eibiClient, &EibiClient::updateActiveSpots, Qt::QueuedConnection);
            }
        });
        // Signal/QRM History Markers live exclusively on the SpotHub
        // Display tab (no View-menu duplicate, by design — a single UI
        // surface with no risk of state drift).
        connect(dlg, &DxClusterDialog::sHistoryEnabledToggled, this,
                &MainWindow::applySHistoryEnabled);
        connect(dlg, &DxClusterDialog::sHistoryQrmToggled, this,
                &MainWindow::applySHistoryQrmEnabled);
        connect(dlg, &DxClusterDialog::smartSpotOpacityChanged, this,
                [this](int pct) {
            for (auto* a : m_panStack->allApplets())
                a->spectrumWidget()->setSmartSpotFilterOpacity(pct);
        });
        connect(dlg, &DxClusterDialog::smartSpotDelayChanged, this,
                [this](int seconds) {
            for (auto* a : m_panStack->allApplets())
                a->spectrumWidget()->setSmartSpotFilterDelayS(seconds);
        });
        connect(dlg, &DxClusterDialog::smartSpotMatchHzChanged, this,
                [this](int hz) {
            for (auto* a : m_panStack->allApplets())
                a->spectrumWidget()->setSmartSpotFilterMatchHz(hz);
        });
        connect(dlg, &DxClusterDialog::connectRequested,
                this, [this](const QString& host, quint16 port, const QString& call) {
            QMetaObject::invokeMethod(m_dxCluster, [=, this] { m_dxCluster->connectToCluster(host, port, call); });
        });
        connect(dlg, &DxClusterDialog::disconnectRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("DXCluster")); QMetaObject::invokeMethod(m_dxCluster, [=, this] { m_dxCluster->disconnect(); }); });
        connect(dlg, &DxClusterDialog::rbnConnectRequested,
                this, [this](const QString& host, quint16 port, const QString& call) {
            QMetaObject::invokeMethod(m_rbnClient, [=, this] { m_rbnClient->connectToCluster(host, port, call); });
        });
        connect(dlg, &DxClusterDialog::rbnDisconnectRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("RBN")); QMetaObject::invokeMethod(m_rbnClient, [=, this] { m_rbnClient->disconnect(); }); });
        connect(dlg, &DxClusterDialog::wsjtxStartRequested,
                this, [this](const QString& addr, quint16 port) {
            QMetaObject::invokeMethod(m_wsjtxClient, [=, this] { m_wsjtxClient->startListening(addr, port); });
        });
        connect(dlg, &DxClusterDialog::wsjtxStopRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("WSJT-X")); QMetaObject::invokeMethod(m_wsjtxClient, [=, this] { m_wsjtxClient->stopListening(); }); });
        connect(dlg, &DxClusterDialog::spotCollectorStartRequested,
                this, [this](quint16 port) {
            QMetaObject::invokeMethod(m_spotCollectorClient, [=, this] { m_spotCollectorClient->startListening(port); });
        });
        connect(dlg, &DxClusterDialog::spotCollectorStopRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("SpotCollector")); QMetaObject::invokeMethod(m_spotCollectorClient, [=, this] { m_spotCollectorClient->stopListening(); }); });
        connect(dlg, &DxClusterDialog::potaStartRequested,
                this, [this](int interval) {
            QMetaObject::invokeMethod(m_potaClient, [=, this] { m_potaClient->startPolling(interval); });
        });
        connect(dlg, &DxClusterDialog::potaStopRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("POTA")); QMetaObject::invokeMethod(m_potaClient, [=, this] { m_potaClient->stopPolling(); }); });
        connect(dlg, &DxClusterDialog::eibiStartRequested,
                this, [this] {
            QMetaObject::invokeMethod(m_eibiClient, [this] { m_eibiClient->setEnabled(true); });
        });
        connect(dlg, &DxClusterDialog::eibiStopRequested,
                this, [this] {
            QMetaObject::invokeMethod(m_eibiClient, [this] { m_eibiClient->setEnabled(false); });
        });
        connect(dlg, &DxClusterDialog::eibiUpdateNowRequested,
                this, [this] {
            QMetaObject::invokeMethod(m_eibiClient, &EibiClient::forceUpdate, Qt::QueuedConnection);
        });
        connect(dlg, &DxClusterDialog::n1mmStartRequested,
                this, [this](quint16 port) {
            QMetaObject::invokeMethod(m_n1mmSpotClient, [=, this] { m_n1mmSpotClient->startListening(port); });
        });
        connect(dlg, &DxClusterDialog::n1mmStopRequested,
                this, [this] { QMetaObject::invokeMethod(m_n1mmSpotClient, [=, this] { m_n1mmSpotClient->stopListening(); }); });
#ifdef HAVE_WEBSOCKETS
        connect(dlg, &DxClusterDialog::freedvStartRequested,
                this, [this] { QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->startConnection(); }); });
        connect(dlg, &DxClusterDialog::freedvStopRequested,
                this, [this] { removeClientSpotsOfSource(QStringLiteral("FreeDV")); QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->stopConnection(); }); });
        connect(dlg, &DxClusterDialog::freedvMessageChanged,
                this, [this](const QString& msg) {
            QMetaObject::invokeMethod(m_freedvClient, [this, msg] { m_freedvClient->updateMessage(msg); });
        });
#ifdef HAVE_RADE
        connect(dlg, &DxClusterDialog::freedvReportingToggled,
                this, [this](bool on) {
                    // Build 400: the local FDV (no RADE engine object) too,
                    // and the FDV applet's "Visible" shows the same setting.
                    if (on) {
                        if (m_radeSliceId >= 0)
                            startFreeDvReporting(m_radeSliceId);
                    } else {
                        stopFreeDvReporting(m_radeSliceId);
                    }
                    if (m_appletPanel) {
                        if (auto* fdvApplet = m_appletPanel->radeApplet())
                            fdvApplet->setVisibleChecked(on);
                    }
                });
#endif
#endif
        connect(dlg, &DxClusterDialog::spotsClearedAll,
                this, [this] {
            m_spotDedup.clear();
            m_radioModel.spotModel().clear();
            // Also wipe Signal History + QRM marker state so "Clear All
            // Spots" really does clear every marker shape on the
            // spectrum, not just the DX cluster spots.
            m_sHistoryData.clear();
            m_sHistoryPanState.clear();
            for (auto* a : m_panStack->allApplets()) {
                a->spectrumWidget()->setSHistoryMarkers({});
            }
        });
        // ANAN fork build 1177: the frequency of the spot just double-clicked,
        // for its callsign to the TCI clients (callsignPicked comes after).
        auto pickedMhz = std::make_shared<double>(0.0);
        connect(dlg, &DxClusterDialog::tuneRequested,
                this, [this, pickedMhz](double freqMhz, const QString& spotMode, const QString& comment) {
            *pickedMhz = freqMhz;
            auto* sl = activeSlice();
            if (!sl) return;
            applyTuneRequest(sl, freqMhz, TuneIntent::AbsoluteJump, "dx-cluster");
            // #2298: also auto-switch mode (e.g. SSB→CW) the same way panadapter
            // spot clicks already do, gated by SpotAutoSwitchMode.
            if (AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() != "True")
                return;
            // ANAN fork build 1139: RTTY spots to RTTY, a data mode kept on a guess.
            const QString radioMode = SpotModeResolver::resolveSpotRadioModeFor(
                spotMode, comment, freqMhz, sl->modeList(), sl->mode());
            if (!radioMode.isEmpty() && radioMode != sl->mode())
                sl->setMode(radioMode);
        });
        connect(dlg, &DxClusterDialog::callsignPicked, this,
                [this, pickedMhz](const QString& call) {
            rttyKeyerSetCall(call);   // ANAN fork build 1140
            // Build 1177: as a spot clicked on the panadapter (Thetis): the
            // TCI clients (UCXLog, Log4OM) get clicked_on_spot with the call.
            auto* sl = activeSlice();
            if (!m_radioModel.usesFlexCommandPlane() && tciServer() && sl && !sl->isLocked()
                && *pickedMhz > 0.0)
                tciServer()->notifyCallClicked(call, std::llround(*pickedMhz * 1e6), sl);
            *pickedMhz = 0.0;
        });
        connect(dlg, &QDialog::finished, this, refreshSpots);  // refresh on close
    });
    auto* multiFlexAction = settingsMenu->addAction("multiFLEX...");
    m_multiFlexAction = multiFlexAction;   // hidden by applyCapabilitiesToUi()
                                           // on every non-Flex family
    connect(multiFlexAction, &QAction::triggered,
            this, &MainWindow::showMultiFlexDialog);
    // m_titleBar connect deferred — see after TitleBar creation (~line 2530)
    m_txBandAction = settingsMenu->addAction("TX Band Settings...");
    m_txBandAction->setMenuRole(QAction::NoRole);   // prevent macOS auto-reparenting (#883)
    // ANAN-100D port (operator, 31.10): Flex TX band settings and "Inhibit
    // during TUNE" (Flex ACC/TX1-3 outputs) hidden; the objects stay for the
    // code that dims or triggers them. User Out lives in Setup -> Transmit.
    m_txBandAction->setVisible(false);
    auto* txBandAct = m_txBandAction;
    connect(txBandAct, &QAction::triggered, this, [this] {
        if (!m_radioModel.isConnected()) {
            statusBar()->showMessage("Not connected to radio", 3000);
            return;
        }
        // A canon workspace window: created directly rather than through
        // showOrRaisePersistent(), which would apply View → Frameless Window.
        if (!m_txBandDialog) {
            auto* dialog = new TxBandDialog(&m_radioModel, this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            m_txBandDialog = dialog;
        }
        m_txBandDialog->show();
        m_txBandDialog->raise();
        m_txBandDialog->activateWindow();
    });

    // Inhibit during TUNE submenu — user selects which TX outputs to suppress.
    // Uses QWidgetAction with QCheckBox so the menu stays open for multi-select.
    auto* tuneInhibitMenu = settingsMenu->addMenu("Inhibit during TUNE");
    tuneInhibitMenu->setObjectName(QStringLiteral("tuneInhibitMenu"));
    // Kept as a member so applyCapabilitiesToUi can dim it (with TX Band
    // Settings) on backends with no Flex command plane — doctrine (#5263):
    // dim, never hide.
    m_tuneInhibitMenu = tuneInhibitMenu;
    tuneInhibitMenu->menuAction()->setVisible(false);

    auto& settings = AppSettings::instance();
    struct InhibitDef { const char* label; const char* key; };
    static const InhibitDef inhibitDefs[] = {
        {"None",   "TuneInhibitNone"},
        {"ACC TX", "TuneInhibitAccTx"},
        {"TX1",    "TuneInhibitTx1"},
        {"TX2",    "TuneInhibitTx2"},
        {"TX3",    "TuneInhibitTx3"},
    };

    QCheckBox* noneCb = nullptr;
    QVector<QCheckBox*> outputCbs;
    QList<QAction*> legacyInhibitActions;

    for (const auto& def : inhibitDefs) {
        auto* cb = new QCheckBox(def.label);
        cb->setObjectName(QLatin1String(def.key));
        cb->setAccessibleName(tr("Inhibit %1 during TUNE").arg(QLatin1String(def.label)));
        AetherSDR::ThemeManager::instance().applyStyleSheet(cb, "QCheckBox { color: {{color.text.primary}}; padding: 4px 12px; }"
            "QCheckBox::indicator { width: 14px; height: 14px; }"
            "QCheckBox::indicator:unchecked { border: 1px solid {{color.background.3}}; background: {{color.background.1}}; border-radius: 2px; }"
            "QCheckBox::indicator:checked { border: 1px solid {{color.accent}}; background: {{color.accent}}; border-radius: 2px; }");
        bool on = settings.value(def.key, "False").toString() == "True";
        cb->setChecked(on);

        auto* wa = new QWidgetAction(tuneInhibitMenu);
        wa->setDefaultWidget(cb);
        tuneInhibitMenu->addAction(wa);
        legacyInhibitActions.append(wa);

        if (QString(def.label) == "None")
            noneCb = cb;
        else
            outputCbs.append(cb);
    }

    // Migrate old TuneInhibitAmp → TuneInhibitAccTx
    if (settings.value("TuneInhibitAmp", "").toString() == "True"
        && settings.value("TuneInhibitAccTx", "").toString().isEmpty()) {
        settings.setValue("TuneInhibitAccTx", "True");
        settings.setValue("TuneInhibitNone", "False");
        outputCbs[0]->setChecked(true);  // ACC TX
        if (noneCb) noneCb->setChecked(false);
        settings.save();
    }

    // If no outputs selected, check None
    bool anyOutput = false;
    for (auto* cb : outputCbs) anyOutput |= cb->isChecked();
    if (noneCb && !anyOutput) noneCb->setChecked(true);

    auto syncNone = [noneCb, outputCbs]() {
        bool anyOn = false;
        for (auto* cb : outputCbs) anyOn |= cb->isChecked();
        if (noneCb) {
            QSignalBlocker b(noneCb);
            noneCb->setChecked(!anyOn);
        }
    };

    // "None" unchecks all outputs
    connect(noneCb, &QCheckBox::toggled, this, [noneCb, outputCbs, &settings](bool on) {
        if (on) {
            for (auto* cb : outputCbs) {
                QSignalBlocker b(cb);
                cb->setChecked(false);
            }
            settings.setValue("TuneInhibitAccTx", "False");
            settings.setValue("TuneInhibitTx1", "False");
            settings.setValue("TuneInhibitTx2", "False");
            settings.setValue("TuneInhibitTx3", "False");
            settings.setValue("TuneInhibitNone", "True");
            settings.save();
        } else {
            QSignalBlocker b(noneCb);
            bool anyOn = false;
            for (auto* cb : outputCbs) anyOn |= cb->isChecked();
            if (!anyOn) noneCb->setChecked(true);
        }
    });

    // Each output toggle saves and syncs None
    for (int i = 0; i < outputCbs.size(); ++i) {
        connect(outputCbs[i], &QCheckBox::toggled, this,
                [i, syncNone, &settings](bool on) {
            static const char* keys[] = {"TuneInhibitAccTx", "TuneInhibitTx1",
                                         "TuneInhibitTx2", "TuneInhibitTx3"};
            settings.setValue(keys[i], on ? "True" : "False");
            if (on)
                settings.setValue("TuneInhibitNone", "False");
            syncNone();
            settings.save();
        });
    }

    // A native checkable action avoids embedding/reparenting a QWidget when
    // macOS first materializes this submenu. The legacy multi-select stays intact.
    auto* accInhibitAction = new QAction(tr("ACC TX"), tuneInhibitMenu);
    accInhibitAction->setObjectName(QStringLiteral("tuneInhibitAccTxAction"));
    accInhibitAction->setMenuRole(QAction::NoRole);
    accInhibitAction->setCheckable(true);
    accInhibitAction->setChecked(outputCbs.at(0)->isChecked());
    accInhibitAction->setToolTip(tr("Suppress the accessory connector's PTT output during TUNE."));
    accInhibitAction->setStatusTip(accInhibitAction->toolTip());
    connect(accInhibitAction, &QAction::toggled, outputCbs.at(0), &QCheckBox::setChecked);
    connect(outputCbs.at(0), &QCheckBox::toggled, accInhibitAction, [accInhibitAction](bool checked) {
        const QSignalBlocker blocker(accInhibitAction);
        accInhibitAction->setChecked(checked);
    });

    auto* configureRcaAction = new QAction(tr("Configure RCA suppression…"), tuneInhibitMenu);
    configureRcaAction->setObjectName(QStringLiteral("configureTuneRcaSuppression"));
    configureRcaAction->setMenuRole(QAction::NoRole);
    configureRcaAction->setToolTip(tr("Open TX Band Settings to configure RCA suppression during TUNE for each band."));
    configureRcaAction->setStatusTip(configureRcaAction->toolTip());
    connect(configureRcaAction, &QAction::triggered, m_txBandAction, &QAction::trigger);

    // Firmware replaces the legacy RCA choices with an editor shortcut.
    // Keep the detached actions alive so saved older-firmware choices survive.
    const auto syncTuneOutputOwnership = [this, tuneInhibitMenu, legacyInhibitActions, accInhibitAction, configureRcaAction, outputCbs]() {
        const bool firmwareOwnsRca = m_radioModel.backendCapabilities().tuneOutputSuppression.has_value();
        const QVariant previous = tuneInhibitMenu->property("firmwareOwnsRca");
        if (previous.isValid() && previous.toBool() == firmwareOwnsRca) {
            return;
        }
        tuneInhibitMenu->setProperty("firmwareOwnsRca", firmwareOwnsRca);
        for (QAction* action : legacyInhibitActions) {
            tuneInhibitMenu->removeAction(action);
        }
        tuneInhibitMenu->removeAction(accInhibitAction);
        tuneInhibitMenu->removeAction(configureRcaAction);
        if (firmwareOwnsRca) {
            {
                const QSignalBlocker blocker(accInhibitAction);
                accInhibitAction->setChecked(outputCbs.at(0)->isChecked());
            }
            tuneInhibitMenu->addAction(accInhibitAction);
            tuneInhibitMenu->addAction(configureRcaAction);
        } else {
            for (QAction* action : legacyInhibitActions) {
                tuneInhibitMenu->addAction(action);
            }
        }
    };
    syncTuneOutputOwnership();
    connect(tuneInhibitMenu, &QMenu::aboutToShow, this, syncTuneOutputOwnership);
    connect(&m_radioModel, &RadioModel::tuneOutputControlChanged, this,
            syncTuneOutputOwnership);

    auto* dspAction = settingsMenu->addAction("AetherRX...");
    dspAction->setMenuRole(QAction::NoRole);        // prevent macOS auto-reparenting (#883)
    connect(dspAction, &QAction::triggered, this, [this] {
        ensureAetherRxDialog();
    });

    auto* settingsBrowserAction = settingsMenu->addAction("Settings Browser...");
    settingsBrowserAction->setMenuRole(QAction::NoRole);  // "Settings" in the
                                                          // title — macOS #883
    connect(settingsBrowserAction, &QAction::triggered, this, [this] {
        showOrRaisePersistent(m_settingsBrowserDialog);
    });
    // RX chain DSP tile double-click also opens the full AetherDSP
    // Settings dialog — same entry point as the Settings menu action.
    if (m_appletPanel && m_appletPanel->clientChainApplet()) {
        connect(m_appletPanel->clientChainApplet(),
                &ClientChainApplet::rxDspEditRequested,
                this, [dspAction]() { dspAction->trigger(); });
        // Single-click re-enable of NR2 from LastClientNr also runs
        // through enableNr2WithWisdom (#2275 — direct enable can crash).
        connect(m_appletPanel->clientChainApplet(),
                &ClientChainApplet::rxNr2EnableWithWisdomRequested,
                this, &MainWindow::enableNr2WithWisdom);
    }

    settingsMenu->addSeparator();

    // ANAN fork build 715 (operator, 25.11: "next to Autostart CAT and MIDI
    // add autostart of the radio -- start the radio used last when the
    // program starts; it was there before and we switched it off, make it a
    // menu option"). Off (the default) keeps build 268: the radio found at
    // start is shown and waits for the operator's start. On: the radio
    // connected last (LastConnectedRadioSerial) starts as soon as discovery
    // finds it; another radio still waits (MainWindow::maybeAutoConnectAnan).
    auto* autoRadioAction = settingsMenu->addAction("Autostart Radio with AetherSDR");
    autoRadioAction->setCheckable(true);
    autoRadioAction->setChecked(
        AppSettings::instance().value("AnanAutoStartRadio", "False").toString() == "True");
    connect(autoRadioAction, &QAction::toggled, this, [](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("AnanAutoStartRadio", on ? "True" : "False");
        s.save();
    });

    // CAT: unified port manager (rigctld / TS-2000 / FlexCAT per port)
    auto* autoCatAction = settingsMenu->addAction("Autostart CAT with AetherSDR");
    autoCatAction->setCheckable(true);
    autoCatAction->setChecked(
        AppSettings::instance().value("CatEnabled", "False").toString() == "True");
    connect(autoCatAction, &QAction::toggled, this, [this](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("CatEnabled", on ? "True" : "False");
        s.save();
        applyCatPortCount();
    });

    auto* autoTciAction = settingsMenu->addAction("Autostart TCI with AetherSDR");
    autoTciAction->setCheckable(true);
    autoTciAction->setChecked(
        AppSettings::instance().value("AutoStartTCI", "False").toString() == "True");
    connect(autoTciAction, &QAction::toggled, this, [this](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("AutoStartTCI", on ? "True" : "False");
        s.save();
#ifdef HAVE_WEBSOCKETS
        if (tciServer()) {
            if (on && !tciServer()->isRunning()) {
                int port = s.value("TciPort", "50001").toInt();
                tciServer()->start(static_cast<quint16>(port));
            } else if (!on && tciServer()->isRunning()) {
                tciServer()->stop();
            }
            if (m_appletPanel && m_appletPanel->tciApplet())
                m_appletPanel->tciApplet()->setTciEnabled(on);
        }
#endif
    });

#if !defined(Q_OS_MACOS) && !defined(HAVE_PIPEWIRE)
    // DAX audio bridge requires macOS CoreAudio or Linux with PipeWire.
    // Force off and omit the menu entry on platforms without a bridge (#1556).
    {
        auto& s = AppSettings::instance();
        if (s.value("AutoStartDAX", "False").toString() != "False") {
            s.setValue("AutoStartDAX", "False");
            s.save();
        }
    }
#else
    auto* autoDaxAction = settingsMenu->addAction("Autostart DAX with AetherSDR");
    m_autoDaxAction = autoDaxAction;
    auto* daxAvailability = new ControlAvailabilityRegistry(m_radioModel, this);
    daxAvailability->registerAction(autoDaxAction, tr("DAX audio export is unavailable for this receiver in this build."),
        [](bool connected, const RadioCapabilities& caps) {
            bool nativeReceive = false;
#ifdef HAVE_WEBSOCKETS
            nativeReceive = caps.receiveAudioExport.has_value();
#endif
            return !connected || caps.hasDaxStreams || nativeReceive;
        });
    autoDaxAction->setCheckable(true);
    autoDaxAction->setChecked(
        AppSettings::instance().value("AutoStartDAX", "False").toString() == "True");
    connect(autoDaxAction, &QAction::toggled, this, [this](bool on) {
        auto& s = AppSettings::instance();
        s.setValue("AutoStartDAX", on ? "True" : "False");
        s.save();
        if (m_radioModel.isConnected()) {
            if (on) {
                if (startDax() && m_appletPanel && m_appletPanel->daxApplet())
                    m_appletPanel->daxApplet()->setDaxEnabled(true);
            } else {
                stopDax();
                if (m_appletPanel && m_appletPanel->daxApplet())
                    m_appletPanel->daxApplet()->setDaxEnabled(false);
            }
        }
    });
#endif

    // "Low-Latency DAX (FreeDV)" menu retired in v0.8.19 — the toggle
    // it used to drive is now applied automatically by RADE mode, since
    // RADE was the only consumer that ever actually wanted that route.
    // See AudioEngine::setRadeMode().

    // ── Profiles menu ──────────────────────────────────────────────────────
    m_profilesMenu = menuBar()->addMenu("&Profiles");
    auto* profileMgrAct = m_profilesMenu->addAction("Profile Manager...");
    connect(profileMgrAct, &QAction::triggered, this, [this] {
        showOrRaisePersistent(m_profileManagerDialog, &m_radioModel);
    });
    auto* profileImportExportAct = m_profilesMenu->addAction("Import/Export Profiles...");
    connect(profileImportExportAct, &QAction::triggered, this, [this] {
        showOrRaisePersistent(m_profileImportExportDialog, &m_radioModel);
    });
    m_profilesMenu->addSeparator();

    // Global profile list (populated on connect).  Rebuilt on every
    // globalProfilesChanged() — the radio emits that for both the list and the
    // active-selection ("current") status, so the checkmark tracks the radio's
    // authoritative selection live on all platforms.
    connect(&m_radioModel, &RadioModel::globalProfilesChanged, this, [this] {
        // Delete the old profile actions (after the separator).  Deleting —
        // rather than removeAction() — frees them; removeAction() leaves each
        // QAction parented to the menu, so a session's worth of rebuilds would
        // otherwise accumulate detached actions.
        const auto actions = m_profilesMenu->actions();
        for (int i = 3; i < actions.size(); ++i)  // skip Manager, Import/Export, separator
            delete actions[i];

        // Add the current global profiles.  The radio reports an empty active
        // ("current") until a global profile is explicitly loaded, in which
        // case no item is checked — that is the honest state, not a bug.
        const auto profiles = m_radioModel.globalProfiles();
        const auto active = m_radioModel.activeGlobalProfile();
        for (const auto& name : profiles) {
            auto* act = m_profilesMenu->addAction(name);
            act->setCheckable(true);
            act->setChecked(!active.isEmpty() && name == active);
            connect(act, &QAction::triggered, this, [this, name] {
                m_radioModel.loadGlobalProfile(name);
            });
        }
    });

    // Tools contains the operator's frequently used actions, so keep it ahead
    // of the less frequently changed display options in View.
    auto* toolsMenu = menuBar()->addMenu("&Tools");
    toolsMenu->setToolTipsVisible(true);

    auto* viewMenu = menuBar()->addMenu("&View");
    viewMenu->setToolTipsVisible(true);  // see settingsMenu above (#5546)

    // Workspace canvas (RFC #4887). The Enabled state persists in the workspace
    // document, not a settings key; wireWorkspaceCanvas() re-applies it at
    // startup and enabledChanged corrects the action if enabling fails. Edit
    // Layout arms placement and is session-transient; enabled-but-locked is the
    // operating posture.
    QMenu* wsMenu = viewMenu->addMenu("Workspace &Canvas");
    m_workspaceCanvasAction = wsMenu->addAction("&Enabled");
    m_workspaceCanvasAction->setCheckable(true);
    connect(m_workspaceCanvasAction, &QAction::toggled, this,
            [this](bool on) { toggleWorkspaceCanvas(on); });
    m_workspaceEditAction = wsMenu->addAction("Edit &Layout");
    m_workspaceEditAction->setCheckable(true);
    m_workspaceEditAction->setEnabled(false);   // armed by enabledChanged

    // The workspace switcher (phase 6): rebuilt on every open so the list,
    // check states and bindings are never stale.
    wsMenu->addSeparator();
    QMenu* switcher = wsMenu->addMenu("&Workspaces");
    connect(switcher, &QMenu::aboutToShow, this,
            [this, switcher] { rebuildWorkspaceSwitcherMenu(switcher); });

    // Additional canvas windows (phase 7): rebuilt on every open, same
    // staleness rule as the switcher.
    QMenu* canvasWindows = wsMenu->addMenu("Canvas Wi&ndows");
    connect(canvasWindows, &QMenu::aboutToShow, this,
            [this, canvasWindows] { rebuildCanvasWindowsMenu(canvasWindows); });

    // Applet-panel show/hide and pop-out are now driven entirely from the
    // title-bar dock icons (#1713 Phase 6).  Ctrl+Shift+S retained here as
    // a window-scoped QShortcut so the keystroke survives the View-menu
    // entries being removed.
    auto* popOutShortcut = new QShortcut(QKeySequence("Ctrl+Shift+S"), this);
    connect(popOutShortcut, &QShortcut::activated, this, [this]() {
        // Not in canvas mode (review m1): the panel is hidden there and its
        // shell controls are gone — the shortcut popping an invisible panel
        // out (and persisting the float) bypassed both.
        if (m_workspaceController && m_workspaceController->isEnabled()) {
            return;
        }
        // Same routing as the title-bar pop-out icon so the keystroke and the
        // click cannot drift into different states.
        bool floating = false, dockedLeft = false, visible = false;
        appletPanelState(&floating, &dockedLeft, &visible);
        applyAppletPanelState(!floating, dockedLeft, true);
    });

    // Restore floating state at startup if the user had it floating last
    // time.  Delayed to the next event-loop turn so the splitter has
    // finished its initial layout before we yank the panel out.
    if (AppSettings::instance().value("AppletPanelFloating", "False").toString() == "True") {
        QTimer::singleShot(0, this, [this]() {
            toggleAppletPanelFloating(true);
        });
    }

    // Band Plan submenu — Off / Small / Medium / Large / Huge
    auto* bandPlanMenu = viewMenu->addMenu("Band Plan");
    // Use contains() to distinguish an explicit "Off" (0) from an absent key.
    // Without it, .toInt() returns 0 for both cases and the legacy migration
    // always promotes a saved "Off" back to Small (6) on next launch. (#3358)
    int savedBpSize;
    if (!AppSettings::instance().contains("BandPlanFontSize")) {
        savedBpSize = AppSettings::instance().value("ShowBandPlan", "True").toString() == "True"
                      ? 6 : 0;  // migrate old boolean → default Small
    } else {
        savedBpSize = AppSettings::instance().value("BandPlanFontSize").toInt();
    }
    auto* bpGroup = new QActionGroup(bandPlanMenu);
    struct BpOption { const char* label; int pt; };
    for (auto [label, pt] : {BpOption{"Off", 0}, {"Small", 6}, {"Medium", 10}, {"Large", 12}, {"Huge", 16}}) {
        auto* act = bandPlanMenu->addAction(label);
        act->setCheckable(true);
        act->setChecked(pt == savedBpSize);
        bpGroup->addAction(act);
        connect(act, &QAction::triggered, this, [this, pt] {
            for (auto* a : m_panStack->allApplets())
                a->spectrumWidget()->setBandPlanFontSize(pt);
            AppSettings::instance().setValue("BandPlanFontSize", QString::number(pt));
            AppSettings::instance().save();
        });
    }

    // Spot-marker toggle (#3339) — declutter the strip on dense band plans
    bandPlanMenu->addSeparator();
    const bool bpShowSpots =
        AppSettings::instance().value("BandPlanShowSpots", "True").toString() == "True";
    auto* spotsAct = bandPlanMenu->addAction("Show Spots");
    spotsAct->setCheckable(true);
    spotsAct->setChecked(bpShowSpots);
    connect(spotsAct, &QAction::toggled, this, [this](bool on) {
        for (auto* a : m_panStack->allApplets())
            a->spectrumWidget()->setBandPlanShowSpots(on);
        AppSettings::instance().setValue("BandPlanShowSpots", on ? "True" : "False");
        AppSettings::instance().save();
    });

    // Band plan region selector (#425)
    bandPlanMenu->addSeparator();
    auto* planGroup = new QActionGroup(bandPlanMenu);
    const QString activePlan = m_bandPlanMgr->activePlanName();
    for (const auto& name : m_bandPlanMgr->availablePlans()) {
        auto* act = bandPlanMenu->addAction(name);
        act->setCheckable(true);
        act->setChecked(name == activePlan);
        planGroup->addAction(act);
        connect(act, &QAction::triggered, this, [this, name] {
            m_bandPlanMgr->setActivePlan(name);
        });
    }
    // Build 378: the plan can be chosen in Radio Setup (TX) as well -- the
    // check mark follows.
    connect(m_bandPlanMgr, &BandPlanManager::planChanged, planGroup, [this, planGroup] {
        for (QAction* a : planGroup->actions())
            a->setChecked(a->text() == m_bandPlanMgr->activePlanName());
    });

    // ANAN fork build 790 (operator, 26.11): the band plan colours. One row per
    // colour group of the active plan (with the segment labels it covers) and
    // one for a frequency outside the plan (quick-memory buttons); changes
    // apply at once to the spectrum strip and the quick-memory buttons.
    bandPlanMenu->addSeparator();
    auto* colorsAct = bandPlanMenu->addAction("Colors...");
    connect(colorsAct, &QAction::triggered, this, [this] {
        static QPointer<PersistentDialog> s_dialog;
        if (s_dialog) {
            s_dialog->raise();
            s_dialog->activateWindow();
            return;
        }
        auto* dlg = new PersistentDialog(QStringLiteral("Band Plan Colors"),
                                         QStringLiteral("BandPlanColorsDialogGeometry"), this);
        s_dialog = dlg;
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setObjectName(QStringLiteral("bandPlanColorsDialog"));
        trackPersistentDialog(dlg);
        buildBandPlanColorsDialog(dlg, m_bandPlanMgr);
        dlg->show();
    });
    connect(m_bandPlanMgr, &BandPlanManager::colorsChanged, this, [this] {
        if (m_panStack && m_panStack->bandStackPanel())
            m_panStack->bandStackPanel()->loadBookmarks(m_radioModel.settingsScope(), m_bandPlanMgr);
    });

    // Theme submenu — list every theme ThemeManager discovered in
    // :/themes/ (built-ins) + ~/.config/AetherSDR/themes/ (user themes).
    // setActiveTheme() handles persistence + emits themeChanged so every
    // widget registered through applyStyleSheet re-themes on the next
    // paint, no app restart required.
    auto* themeMenu = viewMenu->addMenu("Theme");
    auto* themeGroup = new QActionGroup(themeMenu);
    auto rebuildThemeMenu = [themeMenu, themeGroup]() {
        themeMenu->clear();
        for (auto* a : themeGroup->actions())
            themeGroup->removeAction(a);
        auto& tm = ThemeManager::instance();
        const QString active = tm.activeTheme();
        for (const QString& name : tm.availableThemes()) {
            auto* act = themeMenu->addAction(name);
            act->setCheckable(true);
            act->setChecked(name == active);
            themeGroup->addAction(act);
            QObject::connect(act, &QAction::triggered, themeMenu, [name] {
                ThemeManager::instance().setActiveTheme(name);
            });
        }
    };
    rebuildThemeMenu();
    // Rebuild whenever the active theme changes (covers in-app theme
    // switches re-checking the right entry, and Phase-5 user themes
    // saved from the editor below appearing in the list immediately).
    QObject::connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                     themeMenu, rebuildThemeMenu);

    // Theme Editor (Phase 5 PR 1) — modeless dialog for live-editing
    // the active theme's colour tokens.  Sits as a sibling of the
    // Theme submenu above (which switches between saved themes);
    // the editor is for authoring a new one.  Open-on-demand; only
    // one instance at a time, cleaned up via WA_DeleteOnClose.
    auto* themeEditorAct = viewMenu->addAction("Theme Editor…");
    connect(themeEditorAct, &QAction::triggered, this, [this] {
        showOrRaisePersistent(m_themeEditorDialog);
    });

    // Global defaults for new slices. Existing VFO flag controls remain
    // per-slice overrides; choosing here also applies to every live slice.
    auto* markerWidthMenu = viewMenu->addMenu("VFO Marker Size");
    auto* markerWidthGroup = new QActionGroup(markerWidthMenu);
    markerWidthGroup->setExclusive(true);
    // Re-read on every open rather than only at build time: Settings ▸ Reset
    // Settings… (same menu bar) clears the stored defaults underneath these,
    // and an exclusive group showing a stale tick offers no way to resync —
    // re-picking the already-checked entry is a no-op to the operator.
    connect(markerWidthMenu, &QMenu::aboutToShow, this, [markerWidthGroup] {
        const int width = VfoWidget::defaultMarkerWidth();
        for (auto* action : markerWidthGroup->actions())
            action->setChecked(action->data().toInt() == width);
    });
    for (const auto& option : {
             std::pair<const char*, int>{"Off", 0},
             {"1 px", 1},
             {"3 px", 3}}) {
        auto* action = markerWidthMenu->addAction(option.first);
        action->setCheckable(true);
        action->setData(option.second);
        action->setChecked(option.second == VfoWidget::defaultMarkerWidth());
        markerWidthGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, width = option.second] {
            VfoWidget::setDefaultMarkerWidth(width);
            // ANAN fork build 835 (a user, 27.11: "View > VFO Marker Size Off,
            // and after a restart the marker is back"). A slice with its own
            // stored width (Slice<N>_MarkerWidth, written by the panadapter's
            // right-click "VFO Marker") loaded that at the next start instead
            // of this default, which was applied to the live slices without
            // being saved for them. The choice here is for every slice: their
            // own widths are dropped, so they follow the default from now on.
            {
                auto& st = AppSettings::instance();
                bool removed = false;
                for (int id = 0; id < 16; ++id) {
                    for (const QString& key : {QStringLiteral("Slice%1_MarkerWidth").arg(id),
                                               QStringLiteral("Slice%1_MarkerThin").arg(id)}) {
                        if (st.contains(key)) {
                            st.remove(key);
                            removed = true;
                        }
                    }
                }
                if (removed)
                    st.save();
            }
            for (auto* vfo : findChildren<VfoWidget*>()) {
                vfo->setMarkerWidth(width, /*persist=*/false);
            }
        });
    }

    auto* filterEdgesMenu = viewMenu->addMenu("VFO Filter Edge");
    auto* filterEdgesGroup = new QActionGroup(filterEdgesMenu);
    filterEdgesGroup->setExclusive(true);
    const bool filterEdgesHidden = VfoWidget::defaultFilterEdgesHidden();
    connect(filterEdgesMenu, &QMenu::aboutToShow, this, [filterEdgesGroup] {
        const bool hidden = VfoWidget::defaultFilterEdgesHidden();
        for (auto* action : filterEdgesGroup->actions())
            action->setChecked(action->data().toBool() == hidden);
    });
    for (const auto& option : {
             std::pair<const char*, bool>{"Show", false},
             {"Hide", true}}) {
        auto* action = filterEdgesMenu->addAction(option.first);
        action->setCheckable(true);
        action->setData(option.second);
        action->setChecked(option.second == filterEdgesHidden);
        filterEdgesGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, hide = option.second] {
            VfoWidget::setDefaultFilterEdgesHidden(hide);
            for (auto* vfo : findChildren<VfoWidget*>()) {
                vfo->setFilterEdgesHidden(hide, /*persist=*/false);
            }
        });
    }

    auto* singleClickTuneAct = viewMenu->addAction("Single-Click to Tune");
    singleClickTuneAct->setCheckable(true);
    singleClickTuneAct->setChecked(
        AppSettings::instance().value("SingleClickTune", "False").toString() == "True");
    connect(singleClickTuneAct, &QAction::toggled, this, [this](bool on) {
        for (auto* a : m_panStack->allApplets())
            a->spectrumWidget()->setSingleClickTune(on);
        AppSettings::instance().setValue("SingleClickTune", on ? "True" : "False");
        AppSettings::instance().save();
    });

    // ANAN fork build 845 (operator, 27.11): "Pan Follows VFO" is gone from
    // the menu. View > Appearance > Panadapter (Jump From Edge, build 844)
    // decides where a receiver tuned to the edge lands -- 0 % is that
    // following -- and the two moved the panadapter against each other.

    // Signal/QRM History Markers live exclusively on the SpotHub Display
    // tab — no View-menu duplicate.  Boot-time state is read here; Display
    // tab toggle signals call applySHistoryEnabled / applySHistoryQrmEnabled
    // (defined in this file) for the live apply + persistence path.
    m_sHistoryEnabled =
        AppSettings::instance().value("SHistoryMarkersEnabled", "False").toString() == "True";
    m_sHistoryQrmEnabled =
        AppSettings::instance().value("SHistoryQrmEnabled", "False").toString() == "True";

    // UI Scale submenu — sets QT_SCALE_FACTOR, applies on restart
    auto* scaleMenu = viewMenu->addMenu("UI Scale");
    int savedScale = AppSettings::instance().value("UiScalePercent", "100").toInt();
    auto* scaleGroup = new QActionGroup(scaleMenu);
    for (int pct : {75, 85, 100, 110, 125, 150, 175, 200}) {
        auto* act = scaleMenu->addAction(QString("%1%").arg(pct));
        act->setCheckable(true);
        act->setChecked(pct == savedScale);
        scaleGroup->addAction(act);
        connect(act, &QAction::triggered, this, [this, pct] {
            applyUiScale(pct);
        });
    }
    scaleMenu->addSeparator();
    auto* zoomInAct = scaleMenu->addAction("Zoom In");
    zoomInAct->setShortcut(QKeySequence("Ctrl+="));
    connect(zoomInAct, &QAction::triggered, this, [this] { stepUiScale(+1); });
    auto* zoomOutAct = scaleMenu->addAction("Zoom Out");
    zoomOutAct->setShortcut(QKeySequence("Ctrl+-"));
    connect(zoomOutAct, &QAction::triggered, this, [this] { stepUiScale(-1); });
    auto* zoomResetAct = scaleMenu->addAction("Reset (100%)");
    zoomResetAct->setShortcut(QKeySequence("Ctrl+0"));
    connect(zoomResetAct, &QAction::triggered, this, [this] { applyUiScale(100); });

    auto* resetOrderAct = viewMenu->addAction("Reset Applet Order");
    connect(resetOrderAct, &QAction::triggered, this, [this] {
        m_appletPanel->resetOrder();
    });

    auto* pskMapAction = viewMenu->addAction("AetherMap...");
    pskMapAction->setMenuRole(QAction::NoRole);
    connect(pskMapAction, &QAction::triggered,
            this, &MainWindow::showPskReporterMapDialog);

    auto* callsignLookupAct = viewMenu->addAction("Callsign Lookup...");
    callsignLookupAct->setMenuRole(QAction::NoRole);
    callsignLookupAct->setShortcut(QKeySequence("Ctrl+Shift+L"));
    callsignLookupAct->setToolTip("Look up a callsign on QRZ.com");
    connect(callsignLookupAct, &QAction::triggered,
            this, [this] { showCallsignLookupDialog(); });

#ifdef HAVE_WEBSOCKETS
    auto* fdvReporterAct = viewMenu->addAction(tr("FreeDV Reporter..."));
    connect(fdvReporterAct, &QAction::triggered, this, &MainWindow::showFreeDvReporter);
#endif

    viewMenu->addSeparator();
    // ANAN fork build 814 (operator, 27.11): View > Appearance..., a window of
    // the fork's own look settings, between separators. First group: Meters.
    auto* appearanceAct = viewMenu->addAction(QStringLiteral("Appearance..."));
    appearanceAct->setMenuRole(QAction::NoRole);
    connect(appearanceAct, &QAction::triggered, this, [this] {
        static QPointer<PersistentDialog> s_dialog;
        if (s_dialog) {
            s_dialog->raise();
            s_dialog->activateWindow();
            return;
        }
        auto* dlg = new PersistentDialog(QStringLiteral("Appearance"),
                                         QStringLiteral("AppearanceDialogGeometry"), this);
        s_dialog = dlg;
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setObjectName(QStringLiteral("appearanceDialog"));
        trackPersistentDialog(dlg);
        dlg->setMinimumWidth(340);
        auto* root = new QVBoxLayout(dlg->bodyWidget());
        root->setSpacing(10);
        // ── Meters ──
        auto* meters = new QGroupBox(QStringLiteral("Meters"), dlg);
        auto* metersLay = new QVBoxLayout(meters);
        auto* vintage = new QCheckBox(QStringLiteral("Use Icom Vintage Meter"), meters);
        vintage->setObjectName(QStringLiteral("appearanceVintageMeterCheck"));
        vintage->setToolTip(QStringLiteral(
            "The S-meter as a photographed vintage Icom S / RF output meter with a needle\n"
            "(receive: S scale; transmit: RF output in % of the rated power).\n"
            "Photo: Chaz360, Wikimedia Commons, CC BY-SA 4.0."));
        vintage->setChecked(m_appletPanel && m_appletPanel->vintageMeter());
        metersLay->addWidget(vintage);
        // Build 893 (operator, 29.11): the SWR on the S-meter while transmitting.
        auto* showSwr = new QCheckBox(QStringLiteral("Show SWR on S-Meter"), meters);
        showSwr->setObjectName(QStringLiteral("appearanceShowSwrOnSMeterCheck"));
        showSwr->setToolTip(QStringLiteral(
            "While transmitting, the SWR (as on the multi meter) at the bottom right of the\n"
            "S-meter: green up to 2.00, yellow up to 3.00, red above."));
        showSwr->setChecked(m_appletPanel && m_appletPanel->sMeterWidget()
                            && m_appletPanel->sMeterWidget()->showSwrReadout());
        metersLay->addWidget(showSwr);
        // Build 1018 (operator, 08.12): the frequency and the S-meter's level
        // of the signal at the panadapter's cross cursor.
        auto* markerData = new QCheckBox(QStringLiteral("Show Markers Data"), meters);
        markerData->setObjectName(QStringLiteral("appearanceShowMarkersDataCheck"));
        markerData->setToolTip(QStringLiteral(
            "Next to the cross cursor on the panadapter and the waterfall: the frequency, and\n"
            "below it the level of the signal under the cross (and in S units). With Show Max\n"
            "in Filter, a third line: that level minus the strongest bubble's."));
        markerData->setChecked(AetherSDR::anan::AnanUiState::instance().panShowMarkerData);
        metersLay->addWidget(markerData);
        connect(markerData, &QCheckBox::toggled, this, [](bool on) {
            AetherSDR::anan::AnanUiState::instance().setPanShowMarkerData(on);
        });
        // Build 1114 (operator, 18.12): bubbles at the strongest bins in the
        // active receiver's filter, with their level -- Thetis' peak blobs.
        {
            const auto& ui = AetherSDR::anan::AnanUiState::instance();
            auto* maxInFilter = new QCheckBox(QStringLiteral("Show Max in Filter"), meters);
            maxInFilter->setObjectName(QStringLiteral("appearanceShowMaxInFilterCheck"));
            maxInFilter->setToolTip(QStringLiteral(
                "A bubble at the strongest bin in the active receiver's filter, with its level on the\n"
                "S-meter's scale. Peaks: how many of the strongest (none within 10 pixels of a\n"
                "stronger one; 0: none drawn, the strongest is still measured for the marker's third\n"
                "line). Hold: each bubble, and the marker's level under the cross, keeps its peak this\n"
                "long, then goes -- or, with Drop, falls at this rate until the signal takes it up again."));
            maxInFilter->setChecked(ui.panMaxInFilter);
            metersLay->addWidget(maxInFilter);
            auto* row = new QHBoxLayout;
            row->setContentsMargins(20, 0, 0, 0);
            row->setSpacing(6);
            auto* peaksLbl = new QLabel(QStringLiteral("Peaks"), meters);
            auto* peaks = new QSpinBox(meters);
            peaks->setObjectName(QStringLiteral("appearanceMaxPeaksSpin"));
            peaks->setRange(0, 20);   // build 1123: 0 = no bubble drawn, still measured
            peaks->setValue(ui.panMaxPeaks);
            auto* hold = new QCheckBox(QStringLiteral("Hold"), meters);
            hold->setObjectName(QStringLiteral("appearanceMaxHoldCheck"));
            hold->setChecked(ui.panMaxHold);
            auto* holdMs = new QSpinBox(meters);
            holdMs->setObjectName(QStringLiteral("appearanceMaxHoldMsSpin"));
            holdMs->setRange(100, 10000);
            holdMs->setSingleStep(100);
            holdMs->setSuffix(QStringLiteral(" ms"));
            holdMs->setValue(ui.panMaxHoldMs);
            auto* drop = new QCheckBox(QStringLiteral("Drop"), meters);
            drop->setObjectName(QStringLiteral("appearanceMaxDropCheck"));
            drop->setChecked(ui.panMaxDrop);
            auto* dropRate = new QSpinBox(meters);
            dropRate->setObjectName(QStringLiteral("appearanceMaxDropRateSpin"));
            dropRate->setRange(1, 60);
            dropRate->setSuffix(QStringLiteral(" dB/s"));
            dropRate->setValue(ui.panMaxDropDbS);
            row->addWidget(peaksLbl);
            row->addWidget(peaks);
            row->addWidget(hold);
            row->addWidget(holdMs);
            row->addWidget(drop);
            row->addWidget(dropRate);
            row->addStretch(1);
            metersLay->addLayout(row);
            const auto apply = [maxInFilter, peaks, hold, holdMs, drop, dropRate, peaksLbl]() {
                const bool on = maxInFilter->isChecked();
                peaksLbl->setEnabled(on);
                peaks->setEnabled(on);
                hold->setEnabled(on);
                holdMs->setEnabled(on && hold->isChecked());
                drop->setEnabled(on && hold->isChecked());
                dropRate->setEnabled(on && hold->isChecked() && drop->isChecked());
                AetherSDR::anan::AnanUiState::instance().setPanMaxInFilter(
                    on, peaks->value(), hold->isChecked(), holdMs->value(), drop->isChecked(), dropRate->value());
            };
            apply();
            connect(maxInFilter, &QCheckBox::toggled, this, [apply](bool) { apply(); });
            connect(hold, &QCheckBox::toggled, this, [apply](bool) { apply(); });
            connect(drop, &QCheckBox::toggled, this, [apply](bool) { apply(); });
            connect(peaks, QOverload<int>::of(&QSpinBox::valueChanged), this, [apply](int) { apply(); });
            connect(holdMs, QOverload<int>::of(&QSpinBox::valueChanged), this, [apply](int) { apply(); });
            connect(dropRate, QOverload<int>::of(&QSpinBox::valueChanged), this, [apply](int) { apply(); });
        }
        connect(showSwr, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("SMeterShowSwr"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel && m_appletPanel->sMeterWidget())
                m_appletPanel->sMeterWidget()->setShowSwrReadout(on);
        });
        root->addWidget(meters);
        // ── Mic applet ── (ANAN fork build 1074, operator 15.12)
        auto* micGroup = new QGroupBox(QStringLiteral("Mic Applet"), dlg);
        auto* micLay = new QVBoxLayout(micGroup);
        auto* showVox = new QCheckBox(QStringLiteral("Show VOX Settings"), micGroup);
        showVox->setObjectName(QStringLiteral("appearanceShowVoxSettingsCheck"));
        showVox->setToolTip(QStringLiteral(
            "Shows the VOX rows in the Mic applet, under TX Low / TX High: the VOX button with\n"
            "the trigger level (on the Level gauge's scale), Delay (how long the transmitter\n"
            "stays on after the voice), and Anti with its margin (the loudspeaker's receive audio\n"
            "does not key the transmitter). Hidden, VOX is off."));
        showVox->setChecked(AppSettings::instance().value(QStringLiteral("ShowVoxSettings"),
                                                         QStringLiteral("False")).toString()
                            == QLatin1String("True"));
        micLay->addWidget(showVox);
        connect(showVox, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowVoxSettings"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel && m_appletPanel->phoneCwApplet())
                m_appletPanel->phoneCwApplet()->setVoxSettingsShown(on);
        });
        root->addWidget(micGroup);
        // ── Title Bar ── (ANAN fork build 892, operator 29.11)
        auto* titleGroup = new QGroupBox(QStringLiteral("Title Bar"), dlg);
        auto* titleLay = new QVBoxLayout(titleGroup);
        auto* simplePower = new QCheckBox(QStringLiteral("Simple Power Button"), titleGroup);
        simplePower->setObjectName(QStringLiteral("appearanceSimplePowerCheck"));
        simplePower->setToolTip(QStringLiteral(
            "The radio's tab in the title bar becomes a power button: the power symbol,\n"
            "lit while the radio is connected. A click starts / stops the radio, as the tab does;\n"
            "the radio's name is in the tooltip."));
        simplePower->setChecked(RadioTab::simplePower());
        titleLay->addWidget(simplePower);
        connect(simplePower, &QCheckBox::toggled, this, [this](bool on) {
            RadioTab::setSimplePower(on);
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("TitleBarSimplePowerButton"),
                        on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_titleBar && m_titleBar->radioTabBar())
                m_titleBar->radioTabBar()->applySimplePower();
        });
        // Build 894 (operator, 29.11): two side panels.
        auto* twoPanels = new QCheckBox(QStringLiteral("Show 2 Side Panels"), titleGroup);
        twoPanels->setObjectName(QStringLiteral("appearanceTwoSidePanelsCheck"));
        twoPanels->setToolTip(QStringLiteral(
            "Adds a title-bar button for two applet panels, one on each side of the panadapter.\n"
            "In that mode the panel cannot be popped out (its pop-out button is hidden); drag a\n"
            "tile's title bar to the other panel to move it there. The two-panel layout is\n"
            "remembered on its own; the one-panel layout stays as it is."));
        twoPanels->setChecked(dualPanelsAllowed());
        titleLay->addWidget(twoPanels);
        connect(twoPanels, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowTwoSidePanels"),
                        on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (!on) {
                // Back to one panel; the choice of two is kept for later.
                setDualPanels(false, /*persist=*/false);
            } else if (st.value(QStringLiteral("AppletPanelDual"), QStringLiteral("False"))
                           .toString() == QLatin1String("True")) {
                bool floating = false, dockedLeft = false, visible = false;
                appletPanelState(&floating, &dockedLeft, &visible);
                setDualPanels(true, /*persist=*/false);
                applyAppletPanelState(false, dockedLeft, true);
            }
            updateDualTitleBar();
        });
        // Build 948 (operator, 1.12): the popped-out applets stay on screen
        // while the main window is minimized (MainWindow::keepFloatingAppletsOnMinimize).
        auto* appletsMin = new QCheckBox(QStringLiteral("Show Applets when minimized"), titleGroup);
        appletsMin->setObjectName(QStringLiteral("appearanceShowAppletsMinimizedCheck"));
        appletsMin->setToolTip(QStringLiteral(
            "Popped-out applets stay where they are when the main window is minimized\n"
            "(otherwise Windows hides them with it). Windows only."));
        appletsMin->setChecked(AppSettings::instance()
                                   .value(QStringLiteral("ShowAppletsWhenMinimized"), QStringLiteral("False"))
                                   .toString() == QLatin1String("True"));
        titleLay->addWidget(appletsMin);
        connect(appletsMin, &QCheckBox::toggled, this, [](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowAppletsWhenMinimized"),
                        on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
        });
        // Build 950 (operator, 1.12): the SWL button in the panadapters' band
        // panels and in the Band applet (the broadcast bands, as Thetis).
        auto* swlBtn = new QCheckBox(QStringLiteral("Show SWL Button"), titleGroup);
        swlBtn->setObjectName(QStringLiteral("appearanceShowSwlButtonCheck"));
        swlBtn->setToolTip(QStringLiteral(
            "A yellow SWL button beside GEN in the band panel and the Band applet. It shows the\n"
            "broadcast bands (LMF, 120 ... 11 m) in place of the band buttons; HF brings\n"
            "them back. Each broadcast band keeps its own memory, as a band does (no transmit settings)."));
        swlBtn->setChecked(BandSettings::swlEnabled());
        titleLay->addWidget(swlBtn);
        connect(swlBtn, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowSwlButton"),
                        on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            BandSettings::setSwlEnabled(on);
            if (m_panStack) {
                for (auto* applet : m_panStack->allApplets()) {
                    if (applet && applet->spectrumWidget() && applet->spectrumWidget()->overlayMenu())
                        applet->spectrumWidget()->overlayMenu()->setSwlButtonShown(on);
                }
            }
            if (m_appletPanel && m_appletPanel->bandApplet())
                m_appletPanel->bandApplet()->setSwlButtonShown(on);
        });
        // Build 1187 (operator, 28.12): the DRM button on the applet bar.
        auto* drmBtn = new QCheckBox(QStringLiteral("Show DRM Button"), titleGroup);
        drmBtn->setObjectName(QStringLiteral("appearanceShowDrmButtonCheck"));
        drmBtn->setToolTip(QStringLiteral(
            "The DRM button on the applet bar, which opens the DRM receiver applet.\n"
            "Off: the button and the applet are hidden; the applet's settings are kept."));
        drmBtn->setChecked(AppSettings::instance()
                               .value(QStringLiteral("ShowDrmButton"), QStringLiteral("False"))
                               .toString() == QLatin1String("True"));
        titleLay->addWidget(drmBtn);
        connect(drmBtn, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowDrmButton"),
                        on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel)
                m_appletPanel->setDrmButtonShown(on);
        });
        // ANAN fork build 1218 (operator, 30.12): the ROT applet's bar button.
        // Build 1219: here, under Show DRM Button (was in Extra Applets).
        auto* rotChk = new QCheckBox(QStringLiteral("Rotator Applet"), titleGroup);
        rotChk->setObjectName(QStringLiteral("appearanceRotatorApplet"));
        rotChk->setToolTip(QStringLiteral(
            "Puts the ROT button on the applet bar: an antenna rotator through PSTRotator\n"
            "(its UDP Control) or Hamlib's rotctld. Off: the button goes and the link closes."));
        rotChk->setChecked(AppSettings::instance()
                               .value(QStringLiteral("RotatorAppletEnabled"), QStringLiteral("False"))
                               .toString() == QStringLiteral("True"));
        titleLay->addWidget(rotChk);
        connect(rotChk, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("RotatorAppletEnabled"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel)
                m_appletPanel->setRotatorVisible(on);
        });
        // ANAN fork build 1234 (operator, 31.12): the FM applet's bar button,
        // as the ROT one (on by default).
        auto* fmChk = new QCheckBox(QStringLiteral("FM Applet"), titleGroup);
        fmChk->setObjectName(QStringLiteral("appearanceFmApplet"));
        fmChk->setToolTip(QStringLiteral(
            "Puts the FM button on the applet bar: CTCSS tone squelch and tone, repeater offset,\n"
            "1750 Hz call beep. Off: the button goes and those options stop (simplex, no tones)."));
        fmChk->setChecked(AppSettings::instance()
                              .value(QStringLiteral("FmAppletEnabled"), QStringLiteral("True"))
                              .toString() == QStringLiteral("True"));
        titleLay->addWidget(fmChk);
        connect(fmChk, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("FmAppletEnabled"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel)
                m_appletPanel->setFmVisible(on);
        });
        // ANAN fork build 1240 (operator, 02.01): the REC applet's bar button,
        // as the FM one (on by default).
        auto* recChk = new QCheckBox(QStringLiteral("REC Applet"), titleGroup);
        recChk->setObjectName(QStringLiteral("appearanceRecApplet"));
        recChk->setToolTip(QStringLiteral(
            "Puts the REC button on the applet bar: ten voice slots recorded from the transmit audio\n"
            "and played on the air (voice modes only). Off: the button goes, recording and playing stop."));
        recChk->setChecked(AppSettings::instance()
                               .value(QStringLiteral("RecAppletEnabled"), QStringLiteral("True"))
                               .toString() == QStringLiteral("True"));
        titleLay->addWidget(recChk);
        connect(recChk, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("RecAppletEnabled"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_appletPanel)
                m_appletPanel->setRecVisible(on);
        });
        // ANAN fork build 1239 (operator, 02.01: "make this button's display
        // switchable in Appearance, add a Show TNF button check box"): the +TNF
        // button of the panadapter menu, on by default. Only the button: notches
        // already placed stay, and the panadapter's right-click still adds one.
        auto* tnfChk = new QCheckBox(QStringLiteral("Show TNF Button"), titleGroup);
        tnfChk->setObjectName(QStringLiteral("appearanceShowTnfButton"));
        tnfChk->setToolTip(QStringLiteral("Shows the +TNF button (add a notch filter) in the panadapter menu."));
        tnfChk->setChecked(AppSettings::instance()
                               .value(QStringLiteral("ShowTnfButton"), QStringLiteral("True"))
                               .toString() == QStringLiteral("True"));
        titleLay->addWidget(tnfChk);
        connect(tnfChk, &QCheckBox::toggled, this, [this](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("ShowTnfButton"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_panStack) {
                for (auto* applet : m_panStack->allApplets()) {
                    if (applet && applet->spectrumWidget() && applet->spectrumWidget()->overlayMenu())
                        applet->spectrumWidget()->overlayMenu()->setTnfButtonShown(on);
                }
            }
        });
        root->addWidget(titleGroup);
        // ── Bottom Panel ── (builds 819-823) Elements of the bottom bar. Left
        // ones are added left to right, right ones right to left; one switched
        // on goes after the last (left) / before the first (right) and keeps
        // that place (MainWindow::setBottomPanelElement).
        auto* bottom = new QGroupBox(QStringLiteral("Bottom Panel"), dlg);
        // Build 824 (operator, 27.11): two columns, to save height.
        auto* bottomLay = new QGridLayout(bottom);
        bottomLay->setHorizontalSpacing(16);
        int bottomIndex = 0;
        struct BottomCheck {
            const char* id;
            const char* text;
            const char* key;
            bool defaultOn;
            const char* objectName;
            const char* tip;
        };
        static constexpr BottomCheck kBottomChecks[] = {
            {"ant", "Show Antenna", "BottomPanelShowAntenna", true, "appearanceShowAntennaCheck",
             "The antennas in use (RX / TX) and the receive-on-TX-antenna arrow."},
            {"tx", "Show TX Button", "BottomPanelShowTx", true, "appearanceShowTxCheck",
             "The TX indicator; a click works as MOX."},
            {"att", "Show Attenuators", "BottomPanelShowAttenuators", false,
             "appearanceShowAttenuatorsCheck",
             "The step attenuators of ADC1 and ADC2 (ATT1 / ATT2, in dB), as last sent to the radio."},
            {"ae", "Fast AeDSP Buttons", "BottomPanelFastAeDsp", false, "appearanceFastAeDspCheck",
             "AeRX / AeTX buttons: a click opens or closes AetherRX / AetherTX,\n"
             "as the DSP flag's AetherRX / AetherTX buttons do."},
            {"dr", "Show Dith and Rand buttons", "BottomPanelShowDithRand", false,
             "appearanceShowDithRandCheck",
             "A1 / A2 buttons: the ANT menu's Dith and Rand of ADC1."},
            {"bands", "Show HAM Bands", "BottomPanelShowHamBands", false,
             "appearanceShowHamBandsCheck",
             "Small band buttons 160 ... 6 m and GEN; the band the active receiver is on is lit."},
            // Build 951 (operator, 1.12).
            {"swl", "Show SWL Bands", "BottomPanelShowSwlBands", false,
             "appearanceShowSwlBandsCheck",
             "Small buttons for the broadcast bands (LMF, 120 ... 11 m), as the HAM bands;\n"
             "the broadcast band the active receiver is on is lit. Each keeps its own band memory."},
            {"modes", "Show Modes", "BottomPanelShowModes", false, "appearanceShowModesCheck",
             "The active receiver's flag mode buttons, small, in two rows of four (they mirror the flag)."},
            // Build 978 (operator, 04.12).
            {"aedsp", "Show AetherDSP Presets", "BottomPanelShowAeDspPresets", false,
             "appearanceShowAeDspPresetsCheck",
             "AeR1 ... AeR4 (AetherRX) over AeT1 ... AeT4 (AetherTX): a click applies the preset,\n"
             "a click on the lit one gives the own settings back; right-click: Save the current settings."},
            {"station", "Show Station Name", "BottomPanelShowStationName", true,
             "appearanceShowStationNameCheck",
             "The station name (the radio's nickname) in the middle of the bottom bar."},
            {"cpu", "Show CPU Usage", "BottomPanelShowCpu", true, "appearanceShowCpuCheck",
             "The program's CPU usage and memory, on the right of the bottom bar."},
            {"utc", "Show UTC Time", "BottomPanelShowUtc", true, "appearanceShowUtcCheck",
             "The UTC clock, on the right of the bottom bar."},
        };
        for (const BottomCheck& def : kBottomChecks) {
            auto* cb = new QCheckBox(QString::fromLatin1(def.text), bottom);
            cb->setObjectName(QString::fromLatin1(def.objectName));
            cb->setToolTip(QString::fromLatin1(def.tip));
            cb->setChecked(AppSettings::instance()
                .value(QString::fromLatin1(def.key),
                       def.defaultOn ? QStringLiteral("True") : QStringLiteral("False"))
                .toString() == QLatin1String("True"));
            bottomLay->addWidget(cb, bottomIndex / 2, bottomIndex % 2);
            ++bottomIndex;
            const QString id = QString::fromLatin1(def.id);
            // Applied at once.
            if (id == QLatin1String("station")) {
                connect(cb, &QCheckBox::toggled, this, [this](bool on) {
                    AppSettings::instance().setValue(QStringLiteral("BottomPanelShowStationName"),
                                                     on ? QStringLiteral("True") : QStringLiteral("False"));
                    if (m_stationNickLabel) {
                        m_stationNickLabel->setVisible(on);
                        updateStatusBarMinimumWidth();
                    }
                });
            } else {
                connect(cb, &QCheckBox::toggled, this, [this, id](bool on) {
                    setBottomPanelElement(id, on);
                });
            }
        }
        root->addWidget(bottom);
        // ── Panadapter ── (build 844, operator 27.11) Where a receiver tuned
        // to the edge lands (Hl2Backend::setSliceFrequency): "Jump From Edge"
        // 0 % (no jump: the panadapter moves along with it), 25 % (a quarter
        // of the screen in from that edge), 50 % (the middle); and from which
        // edge -- the screen's, or the end of the band the radio processes
        // (the cropped edges of the captured band; inside it the panadapter
        // stays put even with the receiver off the screen).
        auto* panGroup = new QGroupBox(QStringLiteral("Panadapter"), dlg);
        auto* panLay = new QGridLayout(panGroup);
        panLay->setHorizontalSpacing(16);
        auto* jumpLbl = new QLabel(QStringLiteral("Jump From Edge"), panGroup);
        auto* jumpCombo = new QComboBox(panGroup);
        jumpCombo->setObjectName(QStringLiteral("appearancePanJumpCombo"));
        for (int pct : {0, 25, 50})
            jumpCombo->addItem(QStringLiteral("%1 %").arg(pct), pct);
        jumpCombo->setToolTip(QStringLiteral(
            "Where a receiver tuned to the edge of the panadapter lands:\n"
            "0 % -- no jump, the panadapter moves along with it;\n"
            "25 % -- a quarter of the screen in from that edge; 50 % -- the middle."));
        {
            const int cur = AppSettings::instance().value(QStringLiteral("PanJumpFromEdgePct"), 25).toInt();
            const int idx = jumpCombo->findData(cur);
            jumpCombo->setCurrentIndex(idx >= 0 ? idx : 1);
        }
        auto* fromDisplay = new QCheckBox(QStringLiteral("Jump From The Display"), panGroup);
        fromDisplay->setObjectName(QStringLiteral("appearancePanJumpFromDisplay"));
        fromDisplay->setToolTip(QStringLiteral("The jump fires at the edge of the screen."));
        auto* fromEnd = new QCheckBox(QStringLiteral("Jump From The End"), panGroup);
        fromEnd->setObjectName(QStringLiteral("appearancePanJumpFromEnd"));
        fromEnd->setToolTip(QStringLiteral(
            "The jump fires at the end of the band the radio processes (the cropped edges);\n"
            "zoomed in, the panadapter stays put until then, even with the receiver off the screen."));
        auto* fromGroup = new QButtonGroup(panGroup);
        fromGroup->setExclusive(true);
        fromGroup->addButton(fromDisplay);
        fromGroup->addButton(fromEnd);
        const bool endOn = AppSettings::instance()
            .value(QStringLiteral("PanJumpFromEnd"), QStringLiteral("False")).toString() == QLatin1String("True");
        fromEnd->setChecked(endOn);
        fromDisplay->setChecked(!endOn);
        panLay->addWidget(jumpLbl, 0, 0);
        panLay->addWidget(jumpCombo, 0, 1);
        panLay->addWidget(fromDisplay, 1, 0);
        panLay->addWidget(fromEnd, 1, 1);
        // Build 870 (operator, 28.11): the zoom group and the indicators
        // beside it in a bottom corner of the waterfall, on a backdrop. Build
        // 891 (operator, 29.11): the bottom-left choice removed -- one
        // checkbox, bottom right (PanZoomCorner 2; a stored 1 is read as 2);
        // and the same for the slice title: bottom left, same backdrop.
        auto* zoomBottom = new QCheckBox(QStringLiteral("Zoom on Bottom"), panGroup);
        zoomBottom->setObjectName(QStringLiteral("appearanceZoomBottom"));
        zoomBottom->setToolTip(QStringLiteral(
            "The zoom and rate buttons and the indicators beside them (WIDE, preamp, RF gain,\n"
            "WNB, K/A/SFI) move from the top right of the panadapter to the bottom right of the\n"
            "waterfall, on a half-transparent background. Off: top right."));
        zoomBottom->setChecked(SpectrumWidget::zoomCorner() != 0);
        auto* sliceBottom = new QCheckBox(QStringLiteral("Slice on Bottom"), panGroup);
        sliceBottom->setObjectName(QStringLiteral("appearanceSliceBottom"));
        sliceBottom->setToolTip(QStringLiteral(
            "The slice title (and the grip beside it) moves from the top left of the panadapter\n"
            "to the bottom left of the waterfall, on a half-transparent background. Off: top left."));
        sliceBottom->setChecked(PanadapterApplet::sliceOnBottom());
        panLay->addWidget(zoomBottom, 2, 0);
        panLay->addWidget(sliceBottom, 2, 1);
        // Build 1018 (operator, 08.12: "the level scale does not match the
        // S-meter"): what the panadapter's level scale is referred to, for
        // every radio. Noise: a point reads the noise in 500 Hz (a carrier
        // reads above its power on narrow bins). Carrier: a carrier reads what
        // the S-meter reads (the noise then reads in the trace's own
        // resolution and moves with the zoom). And the S-meter's ATT / LNA
        // options of Setup > Receive, on the panadapter too.
        auto* scaleNoise = new QCheckBox(QStringLiteral("Noise Scale (dBm / 500 Hz)"), panGroup);
        scaleNoise->setObjectName(QStringLiteral("appearancePanScaleNoise"));
        scaleNoise->setToolTip(QStringLiteral(
            "The level scale reads the noise in 500 Hz at any zoom: the noise floor stays where it is.\n"
            "A steady carrier reads higher than on the S-meter, the more so the narrower the bins."));
        auto* scaleCarrier = new QCheckBox(QStringLiteral("Carrier Scale (as S-Meter)"), panGroup);
        scaleCarrier->setObjectName(QStringLiteral("appearancePanScaleCarrier"));
        scaleCarrier->setToolTip(QStringLiteral(
            "The level scale reads a steady carrier's power as the S-meter does, at any zoom.\n"
            "The noise floor then reads the noise in one point of the trace and moves with the zoom.\n"
            "The noise and AGC lines stay on the noise as drawn; their labels stay in dBm / 500 Hz."));
        auto* scaleGroup = new QButtonGroup(panGroup);
        scaleGroup->setExclusive(true);
        scaleGroup->addButton(scaleNoise);
        scaleGroup->addButton(scaleCarrier);
        auto* scaleAttLna = new QCheckBox(QStringLiteral("S-Meter ATT / LNA on Scale"), panGroup);
        scaleAttLna->setObjectName(QStringLiteral("appearancePanScaleAttLna"));
        scaleAttLna->setToolTip(QStringLiteral(
            "The S-meter's ATT and LNA options (Setup > Receive) apply to the panadapter's scale too,\n"
            "so the attenuator does not move the levels against the S-meter. Off: the panadapter shows\n"
            "the level at the ADC."));
        {
            const auto& ui = AetherSDR::anan::AnanUiState::instance();
            scaleCarrier->setChecked(ui.panCarrierScale);
            scaleNoise->setChecked(!ui.panCarrierScale);
            scaleAttLna->setChecked(ui.panScaleAttLna);
        }
        panLay->addWidget(scaleNoise, 3, 0);
        panLay->addWidget(scaleCarrier, 3, 1);
        panLay->addWidget(scaleAttLna, 4, 0, 1, 2);
        connect(scaleCarrier, &QCheckBox::toggled, this, [scaleAttLna](bool on) {
            AetherSDR::anan::AnanUiState::instance().setPanScale(on, scaleAttLna->isChecked());
        });
        connect(scaleAttLna, &QCheckBox::toggled, this, [scaleCarrier](bool on) {
            AetherSDR::anan::AnanUiState::instance().setPanScale(scaleCarrier->isChecked(), on);
        });
        connect(zoomBottom, &QCheckBox::toggled, this, [this](bool on) {
            const int corner = on ? 2 : 0;
            SpectrumWidget::setZoomCorner(corner);
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("PanZoomCorner"), corner);
            st.save();
            for (SpectrumWidget* sw : findChildren<SpectrumWidget*>())
                sw->applyZoomCorner();
        });
        connect(sliceBottom, &QCheckBox::toggled, this, [this](bool on) {
            PanadapterApplet::setSliceOnBottom(on);
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("PanSliceOnBottom"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
            if (m_panStack) {
                for (PanadapterApplet* pa : m_panStack->allApplets())
                    pa->relayoutHeader();
            }
        });
        root->addWidget(panGroup);
        connect(jumpCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [jumpCombo](int) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("PanJumpFromEdgePct"), jumpCombo->currentData().toInt());
            st.save();
        });
        connect(fromEnd, &QCheckBox::toggled, this, [](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("PanJumpFromEnd"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
        });
        // ── Extra Applets ── (ANAN fork build 864, operator 28.11)
        auto* extraGroup = new QGroupBox(QStringLiteral("Extra Applets"), dlg);
        auto* extraLay = new QHBoxLayout(extraGroup);
        auto* detachFlagBtn = new QPushButton(QStringLiteral("Detach Flag to Applet"), extraGroup);
        detachFlagBtn->setObjectName(QStringLiteral("appearanceDetachFlag"));
        detachFlagBtn->setAutoDefault(false);
        detachFlagBtn->setToolTip(QStringLiteral(
            "The active receiver's flag moves into an applet window of its own (usable on the\n"
            "Workspace Canvas); the panadapter shows no flag for it. Closing that applet puts the\n"
            "flag back on the panadapter. Not for the sub receivers."));
        extraLay->addWidget(detachFlagBtn);
        // Build 868 (operator, 28.11): the bottom panel's band and mode
        // buttons as applets, opened in their own windows.
        auto* extraBandBtn = new QPushButton(QStringLiteral("Extra Band Applet"), extraGroup);
        extraBandBtn->setObjectName(QStringLiteral("appearanceExtraBand"));
        extraBandBtn->setAutoDefault(false);
        extraBandBtn->setToolTip(QStringLiteral(
            "The bottom panel's HAM Bands buttons in an applet of their own; pulled out of\n"
            "the panel the buttons grow and shrink with the window. Closed by its x."));
        auto* extraModeBtn = new QPushButton(QStringLiteral("Extra Mode Applet"), extraGroup);
        extraModeBtn->setObjectName(QStringLiteral("appearanceExtraMode"));
        extraModeBtn->setAutoDefault(false);
        extraModeBtn->setToolTip(QStringLiteral(
            "The bottom panel's Modes buttons in an applet of their own; pulled out of\n"
            "the panel the buttons grow and shrink with the window. Closed by its x."));
        extraLay->addWidget(extraBandBtn);
        extraLay->addWidget(extraModeBtn);
        // Build 900 (operator, 29.11): the Odyssey-3 firmware updater applet
        // (BootLoader 3.3's procedure). Build 901: a button, as its
        // neighbours -- opened in its own window, closed by its x.
        auto* odyFw = new QPushButton(QStringLiteral("Odyssey-3 FW Updater"), extraGroup);
        odyFw->setObjectName(QStringLiteral("appearanceOdysseyFwUpdater"));
        odyFw->setAutoDefault(false);
        odyFw->setToolTip(QStringLiteral(
            "An applet that writes the radio's firmware (.rbf) into a slot of its flash, as the\n"
            "Odyssey bootloader tool 3.3 does: put the radio in bootloader mode, Connect or\n"
            "Discover, choose the slot and the file, Write FW (verified when the bootloader can).\n"
            "Closed by its x."));
        extraLay->addWidget(odyFw);
        connect(odyFw, &QPushButton::clicked, this, [this] {
            if (m_appletPanel)
                m_appletPanel->showClosableApplet(QStringLiteral("ODYFW"));
        });
        extraLay->addStretch(1);
        root->addWidget(extraGroup);
        connect(detachFlagBtn, &QPushButton::clicked, this, [this] { detachActiveFlag(); });
        connect(extraBandBtn, &QPushButton::clicked, this, [this] {
            if (m_appletPanel)
                m_appletPanel->showClosableApplet(QStringLiteral("XBAND"));
        });
        connect(extraModeBtn, &QPushButton::clicked, this, [this] {
            if (m_appletPanel)
                m_appletPanel->showClosableApplet(QStringLiteral("XMODE"));
        });
        root->addStretch(1);
        auto* closeRow = new QHBoxLayout;
        closeRow->addStretch(1);
        auto* closeBtn = new QPushButton(QStringLiteral("Close"), dlg);
        closeRow->addWidget(closeBtn);
        root->addLayout(closeRow);
        connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::close);
        // Applied at once.
        connect(vintage, &QCheckBox::toggled, this, [this](bool on) {
            if (m_appletPanel)
                m_appletPanel->setVintageMeter(on);
        });
        // ANAN fork build 849 (operator, 27.11: "open the Appearance window
        // wider so the labels are not cut"): never narrower than its content
        // wants (the two-column Bottom Panel, the Panadapter row) plus some
        // room, also over a smaller size saved from before.
        root->activate();
        const int wantW = std::max(560, dlg->sizeHint().width() + 40);
        dlg->setMinimumWidth(wantW);
        dlg->show();
        if (dlg->width() < wantW)
            dlg->resize(wantW, dlg->height());
    });
    viewMenu->addSeparator();
    m_minimalModeAction = viewMenu->addAction("Minimal Mode\tCtrl+Shift+M");
    m_minimalModeAction->setCheckable(true);
    m_minimalModeAction->setChecked(
        AppSettings::instance().value("MinimalModeEnabled", "False").toString() == "True");
    connect(m_minimalModeAction, &QAction::toggled, this, [this](bool on) {
        toggleMinimalMode(on);
    });

    auto* framelessAct = viewMenu->addAction("Frameless Window");
    framelessAct->setCheckable(true);
    framelessAct->setShortcut(QKeySequence("Ctrl+Shift+F"));
    framelessAct->setToolTip(
        "Hide the OS title bar.  Drag the AetherSDR title bar to move,\n"
        "double-click to maximize, or use the min/max/close buttons on\n"
        "the right.  Toggle off if your compositor mishandles it.");
    framelessAct->setChecked(
        AppSettings::instance().value("FramelessWindow", "True").toString() == "True");
    connect(framelessAct, &QAction::toggled, this, [this](bool on) {
        setFramelessWindow(on);
    });

    auto* propForecastAct = viewMenu->addAction("Propagation Conditions");
    propForecastAct->setCheckable(true);
    propForecastAct->setChecked(
        AppSettings::instance().value("PropForecastEnabled", "False").toString() == "True");
    connect(propForecastAct, &QAction::toggled, this, [this](bool on) {
        AppSettings::instance().setValue("PropForecastEnabled", on ? "True" : "False");
        AppSettings::instance().save();
        // Enable/disable the client (timer only runs when on)
        m_propForecast->setEnabled(on);
        // Show/hide the overlay on all panadapters immediately
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            applet->spectrumWidget()->setPropForecastVisible(on);
        }
        // If turning off, clear the stale values so they don't reappear
        if (!on) {
            for (PanadapterApplet* applet : m_panStack->allApplets()) {
                applet->spectrumWidget()->setPropForecast(-1, -1, -1);
            }
        }
    });

    auto* packetDecoderAction = viewMenu->addAction("AetherModem...");
    packetDecoderAction->setMenuRole(QAction::NoRole);
    connect(packetDecoderAction, &QAction::triggered,
            this, &MainWindow::showAx25HfPacketDecodeDialog);

    // Copy Assist's menu entry lives on Tools; the status-bar "ASR" toggle and
    // the keyboard shortcut drive the same showCopyAssist() path.

    auto* smartSpotAct = viewMenu->addAction("Smart Spot Filtering");
    smartSpotAct->setCheckable(true);
    smartSpotAct->setToolTip(
        "Dim SSB spots that have no detected voice signal within ±1 kHz.\n"
        "Spots on active frequencies remain at full brightness;\n"
        "unoccupied spots fade to 20% opacity (default, adjustable in\n"
        "SpotHub → Display → Signal History).  CW and digital spots\n"
        "are unaffected.  Requires Signal History to be enabled.");
    m_smartSpotFilterEnabled =
        AppSettings::instance().value("SmartSpotFilterEnabled", "False").toString() == "True";
    smartSpotAct->setChecked(m_smartSpotFilterEnabled);
    connect(smartSpotAct, &QAction::toggled, this, [this](bool on) {
        m_smartSpotFilterEnabled = on;
        if (on) m_smartSpotFilterEnabledMs = QDateTime::currentMSecsSinceEpoch();
        for (auto* a : m_panStack->allApplets())
            a->spectrumWidget()->setSmartSpotFilter(on, m_smartSpotFilterEnabledMs);
        AppSettings::instance().setValue("SmartSpotFilterEnabled", on ? "True" : "False");
        AppSettings::instance().save();
    });

    m_liveCwContactsAction = viewMenu->addAction(tr("Show live CW contacts"));
    m_liveCwContactsAction->setObjectName(QStringLiteral("showLiveCwContacts"));
    m_liveCwContactsAction->setMenuRole(QAction::NoRole);
    m_liveCwContactsAction->setCheckable(true);
    m_liveCwContactsAction->setChecked(CwDecodeSettings::liveContactsEnabled());
    m_liveCwContactsAction->setToolTip(tr("Show station information heard in CW in a separate window."));
    m_liveCwContactsAction->setStatusTip(tr("Show live CW contacts without covering decoded text. Close the contacts window to turn this off."));
    connect(m_liveCwContactsAction, &QAction::toggled,
            this, &MainWindow::setLiveCwContactsVisible);

    auto* fpsMetersAct = viewMenu->addAction("FPS Meters");
    fpsMetersAct->setCheckable(true);
    fpsMetersAct->setShortcut(QKeySequence("Ctrl+F"));
    fpsMetersAct->setChecked(
        AppSettings::instance().value("DisplayFpsMeters", "False").toString() == "True");
    connect(fpsMetersAct, &QAction::toggled, this, [this](bool on) {
        AppSettings::instance().setValue("DisplayFpsMeters", on ? "True" : "False");
        AppSettings::instance().save();
        if (!m_panStack)
            return;
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (auto* sw = applet->spectrumWidget())
                sw->setShowFpsMeters(on);
        }
    });

    viewMenu->addSeparator();
    auto* heartbeatBlinkAct = viewMenu->addAction("Blink Status Indicator");
    heartbeatBlinkAct->setCheckable(true);
    heartbeatBlinkAct->setChecked(
        AppSettings::instance().value("HeartbeatBlinkEnabled", "True").toString() == "True");
    connect(heartbeatBlinkAct, &QAction::toggled, this, [this](bool on) {
        if (m_titleBar) m_titleBar->setBlinkEnabled(on);
    });
    // Keep the menu item in sync when the right-click on the indicator changes the setting
    if (m_titleBar) {
        connect(m_titleBar, &TitleBar::blinkEnabledChanged,
                heartbeatBlinkAct, &QAction::setChecked);
    }

    // Destructive client-store reset: a Settings action, not a Help one (#5570).
    // NoRole is required — macOS would otherwise read "Settings" as a
    // Preferences action and reparent it into the application menu (#883).
    // ANAN fork build 691 (operator, 24.11): Save Settings / Restore Settings
    // above Reset Settings -- every settings store of the program in one file
    // (core/SettingsArchive.h), named aether_settings_<date> by default. A
    // restore takes effect at the next start: the program closes, as after
    // Reset Settings, and puts the file's settings in place when started.
    auto* saveSettingsAction = settingsMenu->addAction("Save Settings...", this, [this] {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        const QString suffix = SettingsArchive::fileSuffix();
        QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("Save Settings"),
            dir + QLatin1Char('/') + SettingsArchive::defaultFileName(),
            QStringLiteral("AetherSDR settings (*.%1)").arg(suffix));
        if (path.isEmpty())
            return;
        if (!path.endsWith(QLatin1Char('.') + suffix, Qt::CaseInsensitive))
            path += QLatin1Char('.') + suffix;
        QString error;
        if (!SettingsArchive::exportTo(path, &error))
            FramelessMessageBox::warning(this, QStringLiteral("Save Settings"), error);
    });
    saveSettingsAction->setMenuRole(QAction::NoRole);
    auto* restoreSettingsAction = settingsMenu->addAction("Restore Settings...", this, [this] {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("Restore Settings"), dir,
            QStringLiteral("AetherSDR settings (*.%1);;All files (*)").arg(SettingsArchive::fileSuffix()));
        if (path.isEmpty())
            return;
        if (FramelessMessageBox::question(
                this, QStringLiteral("Restore Settings"),
                QStringLiteral("Restore all settings from\n%1 ?\n\n"
                               "AetherSDR will close now and start with these settings the "
                               "next time it is opened. The current settings are kept in the "
                               "settings backups.").arg(QDir::toNativeSeparators(path)),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        QString error;
        if (!SettingsArchive::stageRestore(path, &error)) {
            FramelessMessageBox::warning(this, QStringLiteral("Restore Settings"), error);
            return;
        }
        QApplication::quit();
    });
    restoreSettingsAction->setMenuRole(QAction::NoRole);

    auto* resetSettingsAction = settingsMenu->addAction("Reset Settings...", this, [this] {
        SupportDialog::resetSettings(this);
    });
    resetSettingsAction->setMenuRole(QAction::NoRole);

    // ── Tools menu ─────────────────────────────────────────────────────────
    // Operational windows and verbs live here. Reusing the existing QActions
    // preserves their shortcuts and signal paths while changing only IA.
    // Ellipsis: this opens PanLayoutDialog rather than creating immediately,
    // because layout ids are not 1:1 with pan counts (two pans is "2v" or "2h")
    // and the arrangement is the operator's to pick. Shares one handler with the
    // status-bar +PAN affordance so PanadapterLayout is written and applied on
    // both routes instead of only one.
    auto* addPanAction = toolsMenu->addAction("Add Panadapter...");
    m_addPanAction = addPanAction;
    addPanAction->setEnabled(false);
    connect(addPanAction, &QAction::triggered,
            this, &MainWindow::showAddPanadapterDialog);

    // The three checkable panel toggles re-read their own state after the
    // handler runs: triggered() fires *after* Qt has flipped the check mark, and
    // every one of these handlers can legitimately decline (no active pan, keyer
    // indicator disabled), which would otherwise leave the menu asserting a
    // panel is open when it is not.
    auto* aetherialAction = toolsMenu->addAction("AetherTX...");
    m_aetherialAction = aetherialAction;
    aetherialAction->setCheckable(true);
    connect(aetherialAction, &QAction::triggered, this, [this] {
        toggleAetherialStrip();
        updateToolsMenuState();
    });
    // ANAN-100D port (operator, 01.11): AetherRX lives in Tools beside AetherTX.
    settingsMenu->removeAction(dspAction);
    toolsMenu->addAction(dspAction);

    auto* cwKeyerAction = toolsMenu->addAction("CW Keyer");
    m_cwKeyerAction = cwKeyerAction;
    cwKeyerAction->setCheckable(true);
    cwKeyerAction->setEnabled(false);
    connect(cwKeyerAction, &QAction::triggered, this, [this] {
        toggleCwKeyerPanel();
        updateToolsMenuState();
    });

#ifdef AETHER_ASR_ENABLED
    auto* copyAssistAction = toolsMenu->addAction("Copy Assist");
    m_copyAssistAction = copyAssistAction;
    copyAssistAction->setCheckable(true);
    copyAssistAction->setEnabled(false);
    connect(copyAssistAction, &QAction::triggered, this, [this] {
        showCopyAssist();
        updateToolsMenuState();
    });
#endif

    viewMenu->removeAction(packetDecoderAction);
    toolsMenu->addAction(packetDecoderAction);

    toolsMenu->addSeparator();
    auto* preTuneAction = toolsMenu->addAction("Pre-tune ATU Bands...");
    preTuneAction->setVisible(false);   // ANAN-100D port: Flex ATU (operator, 01.11)
    m_preTuneAction = preTuneAction;
    preTuneAction->setEnabled(false);
    preTuneAction->setProperty(kTxKeyingProperty, true);
    connect(preTuneAction, &QAction::triggered, this, [this] {
        if (m_appletPanel && m_appletPanel->txApplet()) {
            m_appletPanel->txApplet()->openPreTuneDialog();
        }
    });
    auto* clearAtuAction = toolsMenu->addAction("Clear ATU Memories...");
    clearAtuAction->setVisible(false);  // ANAN-100D port: Flex ATU (operator, 01.11)
    m_clearAtuAction = clearAtuAction;
    clearAtuAction->setEnabled(false);
    connect(clearAtuAction, &QAction::triggered, this, [this] {
        if (m_appletPanel && m_appletPanel->txApplet()) {
            m_appletPanel->txApplet()->confirmAndClearAtuMemories();
        }
    });
    // Discoverability mitigation for AGC-T calibration's right-click-only
    // entry point (docs/agc-t-calibration-design.md §0 flags this exact
    // tension and prescribes a mitigation — this is the Tools-menu half of
    // it, additive to the slider's right-click menu, not a replacement).
    // Requested by Larry, KE2ET. Targets the active slice, same as the
    // right-click path (RxApplet.cpp) — "the currently selected panadapter."
    // No kTxKeyingProperty: calibration listens to the noise floor, it does
    // not key the transmitter like the two sweeps above it.
    auto* agcTCalibrationAction = toolsMenu->addAction(
        "Calibrate AGC-T...", this, [this] {
        if (auto* s = activeSlice()) {
            showAgcCalibrationDialog(s->sliceId());
        }
    });
    m_agcTCalibrationMenuAction = agcTCalibrationAction;

    toolsMenu->addSeparator();
    viewMenu->removeAction(callsignLookupAct);
    viewMenu->removeAction(pskMapAction);
    toolsMenu->addAction(callsignLookupAct);
    toolsMenu->addAction(pskMapAction);
#ifdef HAVE_WEBSOCKETS
    viewMenu->removeAction(fdvReporterAct);
    toolsMenu->addAction(fdvReporterAct);
#endif

    toolsMenu->addSeparator();
    toolsMenu->addAction(netSchedulerAction);
    toolsMenu->addAction(memoryAction);
    toolsMenu->addAction(waveformsAct);

    // Wideband converter view (docs/HERMES.md §13 item 18), in Tools with the
    // other instrument windows. Gated on RadioCapabilities::widebandConverterView,
    // disabled (not hidden, and not permissive while disconnected: no radio, no
    // converter). QAction has no accessibleDescription, so the reason goes in
    // the status tip, cleared again when the entry is live.
    // ANAN-100D port (03.11): the Wideband Monitor moved from here to the
    // panadapter's "WB" button (SpectrumOverlayMenu, under +RX).
    // HW Diag: the radio's own diagnostics from its status packet (Ethernet,
    // PHY, buffers, codec) -- HwDiagDialog.
    auto* hwDiagAct = toolsMenu->addAction("HW Diag...");
    hwDiagAct->setMenuRole(QAction::NoRole);
    hwDiagAct->setToolTip("The radio's diagnostics: Ethernet errors, PHY, buffers, codec");
    connect(hwDiagAct, &QAction::triggered, this, [this] {
        qInfo() << "HW Diag: opened from Tools";
        showOrRaisePersistent(m_hwDiagDialog, &m_radioModel);
    });
    toolsMenu->addSeparator();
    auto* radioHealthAction = toolsMenu->addAction("Radio Health...", this, [this] {
        auto* dlg = new RadioHealthDialog(&m_radioModel, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    radioHealthAction->setVisible(false);   // ANAN-100D port (operator, 01.11)
    auto* gpsDashboardAction = toolsMenu->addAction("AetherGPS...", this, [this] {
        showGpsLocationDialog();
    });
    toolsMenu->addAction(networkAction);
    toolsMenu->addAction("Runtime Monitor...", this, [this] {
        showSystemInfoDialog();
    });
    // Build 198 (operator, 07.11): the Help menu is gone, and with it Support
    // & Diagnostics' "Open Log Folder"; the logs to send with a report open
    // from here, at the very bottom.
    toolsMenu->addSeparator();
    toolsMenu->addAction("Open Logs", this, [] {
        const QFileInfo fi(LogManager::instance().logFilePath());
        QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
    });
    // Build 216 (operator, 08.11): the log categories (CAT, ...) were only in
    // Help -> Support & Diagnostics, unreachable since build 198.
    toolsMenu->addAction("Log Settings...", this, [this] {
        auto* dlg = new SupportDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setRadioModel(&m_radioModel);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
    });

    m_gpsDashboardAction = gpsDashboardAction;

    // Both passes call the same function: aboutToShow for the human, and
    // applyCapabilitiesToUi() for everything that never pops the menu — most of
    // all the automation bridge, which resolves menu-bar actions in a CLOSED
    // menu bar and honours only isEnabled().
    connect(toolsMenu, &QMenu::aboutToShow, this,
            [this] { updateToolsMenuState(); });
    updateToolsMenuState();

    // ANAN fork build 356 (operator, 13.11: "remove the Window section from
    // the menu, I see nothing useful in it"): Minimize, Full Screen and the
    // list of open windows. Built but not added to the menu bar, as File and
    // Help are; the keyboard shortcuts for minimize and full screen belong to
    // ShortcutManager and keep working.
    auto* windowMenu = new QMenu(QStringLiteral("&Window"), this);
    const auto refreshWindowMenu = [this, windowMenu] {
        const auto shortcutText = [this](const QString& id) {
            const ShortcutManager::Action* action = m_shortcutManager.action(id);
            return action
                ? action->currentKey.toString(QKeySequence::NativeText)
                : QString();
        };
        populateWindowMenu(windowMenu, this,
                           shortcutText(QStringLiteral("window_minimize")),
                           shortcutText(QStringLiteral("window_fullscreen")));
    };
    connect(windowMenu, &QMenu::aboutToShow, this, refreshWindowMenu);
    // Seed actions for bridge/menu discovery before first open. ShortcutManager
    // becomes the sole keyboard owner later in MainWindow construction; the
    // dynamic list and displayed bindings refresh on every aboutToShow edge.
    refreshWindowMenu();

    // ANAN-100D port (operator, 01.11): no Help menu -- everything in it led to
    // aethersdr.com (manual, news, donations, issues, updates). Built but not
    // added, as File is, because other code refers to its actions; About is a
    // menu-bar entry of its own (added at the end of this function).
    auto* helpMenu = new QMenu(QStringLiteral("&Help"), this);
    helpMenu->setToolTipsVisible(true);  // a dimmed item states its reason on hover

    // ── Documentation ─────────────────────────────────────────────────────
    // The online manual (docs.aethersdr.com), its printable PDF, and the Log
    // Analyzer. These open the browser; the bundled guides below work offline.
    DocsLinks::addHelpMenuActions(helpMenu);
    helpMenu->addSeparator();

    // ── Learn & news ──────────────────────────────────────────────────────
    // Orientation first: how to get going, the full manual, and what changed.
    helpMenu->addAction("Getting Started...", this, [this]() {
        auto* dlg = new HelpDialog("Getting Started", ":/help/getting-started.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    helpMenu->addAction("AetherSDR Help...", this, [this]() {
        auto* dlg = new HelpDialog("AetherSDR Help", ":/help/aethersdr-help.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    helpMenu->addAction("What's New...", this, [this]() {
        if (m_whatsNewDialog) {
            m_whatsNewDialog->show();
            m_whatsNewDialog->raise();
            m_whatsNewDialog->activateWindow();
            return;
        }
        m_whatsNewDialog = WhatsNewDialog::showAll(this);
        m_whatsNewDialog->setFramelessMode(
            AppSettings::instance().value("FramelessWindow", "True").toString() == "True");
        trackPersistentDialog(m_whatsNewDialog);
    });
    helpMenu->addSeparator();

    // ── Feature guides ────────────────────────────────────────────────────
    // Deeper topic walkthroughs for specific parts of the app.
    helpMenu->addAction("Understanding Noise Cancellation...", this, [this]() {
        auto* dlg = new HelpDialog("Understanding Noise Cancellation", ":/help/understanding-noise-cancellation.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    auto* controlsHelpAction = helpMenu->addAction("Configuring AetherSDR Controls...", this, [this]() {
        auto* dlg = new HelpDialog("Configuring AetherSDR Controls", ":/help/configuring-aethersdr-controls.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    controlsHelpAction->setMenuRole(QAction::NoRole); // prevent macOS auto-reparenting (#883)
    auto* dataModesAction = helpMenu->addAction("Configuring Data Modes...", this, [this]() {
        auto* dlg = new HelpDialog("Configuring Data Modes", ":/help/understanding-data-modes.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    dataModesAction->setMenuRole(QAction::NoRole); // prevent macOS auto-reparenting (#883)
    helpMenu->addSeparator();

    // ── Community & feedback ──────────────────────────────────────────────
    // Outward-facing links: the website, donations, feature ideas, bug
    // reports, and how to contribute back.
    // Build 730 (operator, 25.11): the fork's own repository; no donation
    // link to the AetherSDR site.
    helpMenu->addAction("Project Page (GitHub)", this, []() {
        QDesktopServices::openUrl(QUrl("https://github.com/Dfinitski/Ater-ugly_fork"));
    });
    helpMenu->addAction(QString::fromUtf8("Submit your Idea... \xF0\x9F\x92\xA1"),
                        this, [this]() {
        if (m_titleBar) m_titleBar->showFeatureRequestDialog();
    });
    // "File an Issue" was previously buried inside the Support dialog; surface
    // it directly so reporting a bug is one click from the Help menu.
    helpMenu->addAction("File an Issue...", this, [this]() {
        SupportDialog::fileIssue(this, &m_radioModel);
    });
    helpMenu->addAction("Contributing to AetherSDR...", this, [this]() {
        auto* dlg = new HelpDialog("Contributing to AetherSDR", ":/help/contributing-to-aethersdr.md", this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    helpMenu->addSeparator();

    // ── Diagnostics & maintenance ─────────────────────────────────────────
    // Tools for capturing logs, chasing slice problems, resetting local
    // settings, and staying up to date.
    helpMenu->addAction("Support && Diagnostics...", this, [this]() {
        auto* dlg = new SupportDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setRadioModel(&m_radioModel);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
    });
    helpMenu->addAction("Slice Troubleshooting...", this, [this]() {
        auto* dlg = new SliceTroubleshootingDialog(
            &m_radioModel, m_audio, this,
            [this]() { return buildControlDevicesSnapshot(); },
            [this]() {
                QJsonObject renderer;
                renderer["available"] = true;
                renderer["description"] = spectrum()
                    ? spectrum()->rendererDescription()
                    : QStringLiteral("No active pan");
                return renderer;
            });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowModality(Qt::ApplicationModal);
        trackPersistentDialog(dlg);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    helpMenu->addAction("Check for Updates...", this, [this]() {
        showUpdatesWindow(true);
    });
    auto* autoUpdateAct = helpMenu->addAction("Check for Updates Automatically");
    m_autoUpdateAction = autoUpdateAct;
    autoUpdateAct->setCheckable(true);
    if (const QString store = UpdateChecker::storeName(); !store.isEmpty()) {
        // The store owns updates here, so the background check never runs.
        const QString reason =
            QStringLiteral("Updates for this copy come from %1.").arg(store);
        autoUpdateAct->setChecked(false);
        autoUpdateAct->setEnabled(false);
        autoUpdateAct->setStatusTip(reason);
        autoUpdateAct->setToolTip(reason);
    } else {
        autoUpdateAct->setChecked(UpdateChecker::checkOnStartup());
        autoUpdateAct->setStatusTip(QStringLiteral(
            "Check for a newer release at startup, at most once a day, and show "
            "UPDATE in the title bar when there is one"));
        connect(autoUpdateAct, &QAction::toggled, this, &MainWindow::setAutomaticUpdateCheck);
    }
    helpMenu->addSeparator();
    auto* aboutAction = menuBar()->addAction(QStringLiteral("&About"));
    aboutAction->setMenuRole(QAction::NoRole);
    connect(aboutAction, &QAction::triggered, this, [this]{
        // Styled to the AetherSDR style guide: an ambient ground, the gradient
        // wordmark, nested build details, and colour only from color.canon.*
        // and color.brand.* tokens.
        // One About at a time: a second click brings the open one forward.
        if (m_aboutWindow) {
            m_aboutWindow->raise();
            m_aboutWindow->activateWindow();
            return;
        }
        auto& tm = AetherSDR::ThemeManager::instance();
        // A CanonWindow: no title bar, rounded corners, the ambient ground,
        // a corner close button; Escape and OK close it too.
        auto* dlg = new CanonWindow(QStringLiteral("About AetherSDR"), this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        m_aboutWindow = dlg;
        dlg->setFixedWidth(470);

        auto* vbox = new QVBoxLayout(dlg->bodyWidget());
        vbox->setSpacing(10);
        vbox->setContentsMargins(24, 26, 24, 22);

        // The mark is dark on a dark ground: a contrast ring and the guide's
        // spark set it apart. SparkRing scales it for the screen's DPR.
        auto* logo = new SparkRing(QPixmap(QStringLiteral(":/icon.png")), 88);
        logo->setAccessibleName(QStringLiteral("AetherSDR logo"));
        vbox->addWidget(logo, 0, Qt::AlignHCenter);
        auto* wordmark = new AboutWordmark;
        tm.applyStyleSheet(wordmark, "background: transparent;");
        vbox->addWidget(wordmark);

        // This fork and its build number, where nobody can miss them.
        auto* fork = new QLabel(QStringLiteral("%1 &nbsp;\u00b7&nbsp; build %2")
                                    .arg(QStringLiteral(AETHER_FORK_NAME))
                                    .arg(AETHER_FORK_BUILD));
        fork->setAlignment(Qt::AlignCenter);
        fork->setTextFormat(Qt::RichText);
        fork->setTextInteractionFlags(Qt::TextSelectableByMouse);
        fork->setToolTip(QStringLiteral("Fork name and build number -- quote them in a bug report."));
        tm.applyStyleSheet(fork, "QLabel { color: {{color.accent.bright}}; font-size: 18px; font-weight: bold; "
                                 "background: transparent; padding: 2px 0 2px 0; }");
        vbox->addWidget(fork);

        // The git SHA identifies the build — useful when bug-reporting against
        // a dev/test build that doesn't correspond to a tagged release. It is
        // captured at build time; see cmake/AetherBuildIdentity.cmake.
        // ANAN fork build 483 (operator, 17.11): the upstream version (v26.10.4)
        // is not shown; in its place, in its font, who made this fork. The
        // base version and the commit stay in the tooltip for bug reports.
        auto* version = new QLabel(QStringLiteral("by N7DDC with RZ3QS contribution"));
        version->setAlignment(Qt::AlignCenter);
        version->setToolTip(QStringLiteral("Based on AetherSDR v%1, commit %2.")
                                .arg(QCoreApplication::applicationVersion(),
                                     QStringLiteral(AETHER_BUILD_SHA)));
        tm.applyStyleSheet(version, "QLabel { color: {{color.canon.muted}}; font-size: 13px; background: transparent; }");
        vbox->addWidget(version);

        auto* blurb = new QLabel(QStringLiteral(
            "Software-defined radio client for devices supporting\n"
            "the openHPSDR protocols."));   // build 490 (operator, 17.11)
        blurb->setAlignment(Qt::AlignCenter);
        blurb->setWordWrap(true);
        tm.applyStyleSheet(blurb, "QLabel { color: {{color.canon.inkSoft}}; font-size: 13px; padding: 2px 0 4px 0; background: transparent; }");
        vbox->addWidget(blurb);

        // Credits, as the licences require: the original work, its founder,
        // its licence, and who modified this version.
        auto* credits = new QFrame;
        credits->setObjectName(QStringLiteral("aboutBuild"));
        tm.applyStyleSheet(credits,
            "QFrame#aboutBuild { background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}}; border-radius: 12px; }"
            "QLabel { background: transparent; border: none; font-size: 12px; color: {{color.canon.inkSoft}}; }"
            "QLabel[role=\"key\"] { color: {{color.canon.muted}}; font-size: 10px; font-weight: bold; }");
        auto* grid = new QGridLayout(credits);
        grid->setContentsMargins(14, 10, 14, 10);
        grid->setHorizontalSpacing(12);
        grid->setVerticalSpacing(5);
        const QList<QPair<QString, QString>> rows = {
            {QStringLiteral("BASED ON"), QStringLiteral("AetherSDR, by the AetherSDR Contributors")},
            {QStringLiteral("FOUNDER"), QStringLiteral("Jeremy Fielder, KK7GWY \u2014 founder and project maintainer of AetherSDR")},
            {QStringLiteral("THIS VERSION"), QStringLiteral("Modified by N7DDC (dfainitski@gmail.com) for the Apache Labs ANAN-100D")},
            {QStringLiteral("DSP"), QStringLiteral("WDSP \u00a9 2011-2026 Warren Pratt, NR0V, and contributors (GPL-2.0-or-later)")},
            {QStringLiteral("FREEDV"), QStringLiteral("codec2 \u00a9 David Rowe, VK5DGR, and contributors (LGPL-2.1); RADE, Opus (BSD)")},
            // Build 815: CC BY-SA 4.0 attribution of the Icom vintage meter photo.
            {QStringLiteral("METER PHOTO"), QStringLiteral("IC-732 S-meter photo by Chaz360, Wikimedia Commons, CC BY-SA 4.0 (creativecommons.org/licenses/by-sa/4.0); needle removed")},
            {QStringLiteral("BUILT WITH"), QStringLiteral("Qt %1 \u00b7 C++20 \u00b7 %2").arg(QString::fromLatin1(qVersion()), QStringLiteral(__DATE__))},
        };
        const QMargins vm = vbox->contentsMargins();
        const int contentWidth = dlg->width() - 2 * CanonWindow::kInset - vm.left() - vm.right();
        QList<QLabel*> values;
        int keyWidth = 0;
        for (int i = 0; i < rows.size(); ++i) {
            auto* k = new QLabel(rows[i].first);
            k->setProperty("role", QStringLiteral("key"));
            auto* v = new QLabel(rows[i].second);
            v->setTextFormat(Qt::PlainText);
            v->setWordWrap(true);
            v->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            v->setTextInteractionFlags(Qt::TextSelectableByMouse);
            grid->addWidget(k, i, 0, Qt::AlignTop | Qt::AlignRight);
            grid->addWidget(v, i, 1, Qt::AlignTop);
            k->ensurePolished();
            keyWidth = std::max(keyWidth, k->sizeHint().width());
            values.append(v);
        }
        grid->setColumnStretch(1, 1);
        const QMargins gm = grid->contentsMargins();
        const int valueWidth = contentWidth - gm.left() - gm.right() - 2 * credits->frameWidth()
                               - grid->horizontalSpacing() - keyWidth;
        for (QLabel* v : values) {
            v->ensurePolished();
            v->setMinimumHeight(v->heightForWidth(valueWidth));
        }
        vbox->addWidget(credits);

        auto* sep = new QFrame;
        sep->setFrameShape(QFrame::HLine);
        sep->setFixedHeight(1);
        tm.applyStyleSheet(sep, "QFrame { background: {{color.canon.line}}; border: none; }");
        vbox->addSpacing(4);
        vbox->addWidget(sep);

        auto* footer = new QLabel(QStringLiteral(
            "\u00a9 2026 AetherSDR Contributors. Modifications \u00a9 2026 N7DDC.\n"
            "This program is free software, licensed under the GNU General Public "
            "License v3. It comes with ABSOLUTELY NO WARRANTY; see the LICENSE and "
            "THIRD_PARTY_LICENSES files for the full terms."));
        footer->setTextFormat(Qt::PlainText);
        footer->setAlignment(Qt::AlignCenter);
        footer->setWordWrap(true);
        tm.applyStyleSheet(footer, "QLabel { color: {{color.canon.muted}}; font-size: 11px; background: transparent; }");
        footer->ensurePolished();
        footer->setMinimumHeight(footer->heightForWidth(contentWidth));
        vbox->addWidget(footer);

        // OK: the primary action, in the brand gradient.
        auto* okBtn = new QPushButton(QStringLiteral("OK"));
        okBtn->setDefault(true);
        tm.applyStyleSheet(okBtn,
            "QPushButton { background: {{color.brand.gradient}}; color: {{color.canon.onAccent}}; font-weight: bold; "
            "font-size: 12px; border: 1px solid transparent; border-radius: 4px; padding: 6px 30px; }"
            "QPushButton:hover { border-color: {{color.canon.aqua}}; }"
            "QPushButton:focus { border: 2px solid {{color.canon.aqua}}; padding: 5px 29px; }");
        connect(okBtn, &QPushButton::clicked, dlg, &QDialog::close);
        vbox->addSpacing(4);
        vbox->addWidget(okBtn, 0, Qt::AlignCenter);

        dlg->show();
        okBtn->setFocus(Qt::OtherFocusReason);   // Enter closes; the corner × stays quiet
    });
}

#ifdef AETHER_ASR_ENABLED
void MainWindow::showCopyAssist()
{
    // Dock the Copy Assist panel under the waterfall of the active panadapter,
    // the same way the CW decode panel docks. First open builds the panel and
    // wires the ASR controller to it; subsequent invocations toggle visibility.
    if (!m_copyAssistController) {
        PanadapterApplet* applet = m_panStack ? m_panStack->activeApplet() : nullptr;
        if (!applet) {
            return;
        }
        m_copyAssistApplet = applet;
        m_copyAssistController = new CopyAssistController(m_audio, applet->copyAssistPanel(), this);
        m_copyAssistController->setReceiver(m_radioModel, activeSlice());
        trackPersistentDialog(m_copyAssistController->settingsDialog());
        // Seed the current frequency so the first "on start" log marker is correct
        // even before any retune fires.
        if (auto* s = activeSlice()) {
            m_copyAssistController->setCurrentFrequency(s->frequency());
        }
    }
    if (m_copyAssistApplet) {
        m_copyAssistApplet->setCopyAssistVisible(!m_copyAssistApplet->isCopyAssistVisible());
    }
    updateKeyerAvailability(); // keep the status-bar ASR indicator in sync
}
#endif

// Right-click on the SPLIT/SWAP badge (#2242, #311): the offsets, Monitor TX,
// and the remembered split audio arrangement.
void MainWindow::showSplitBadgeMenu(int sliceId, const QPoint& globalPos)
{
    SliceModel* rx = nullptr;
    SliceModel* tx = nullptr;
    const bool paired = splitPairForSlice(sliceId, rx, tx);
    // With a split, the offsets retune its TX slice; without one, they enter
    // split on the slice whose badge was clicked (#311). The reason a split
    // cannot be entered goes on the statusTip, which a screen reader announces
    // for a disabled QAction where a tooltip is never read.
    const QString blocker = paired ? QString() : splitEntryBlocker(sliceId);

    const QJsonObject initialQsySettings = m_splitQsySettings.toJson();
    QMenu menu(this);

    // ── One-touch pileup offsets (#311) ──────────────────────────────────
    const double offsets[] = {1.0, 5.0, 10.0};
    for (double khz : offsets) {
        QAction* a = menu.addAction(tr("Split Up %1 kHz").arg(khz, 0, 'g', 2));
        a->setEnabled(blocker.isEmpty());
        if (!blocker.isEmpty())
            a->setStatusTip(blocker);
        connect(a, &QAction::triggered, this,
                [this, khz, sliceId]() { applySplitOffsetKHz(khz, sliceId); });
    }

    // Keep client-side split-on-QSY policy beside the other split actions.
    menu.addSeparator();
    QMenu* splitQsyMenu = menu.addMenu(tr("Split QSY Option"));

    auto* closeSplitCheck = new QCheckBox(
        tr("Close split on QSY"), splitQsyMenu);
    closeSplitCheck->setObjectName(QStringLiteral("splitCloseOnQsy"));
    closeSplitCheck->setAccessibleName(tr("Close split on QSY"));
    closeSplitCheck->setChecked(m_splitQsySettings.closeSplitOnQsy);
    auto* closeSplitAction = new QWidgetAction(splitQsyMenu);
    closeSplitAction->setDefaultWidget(closeSplitCheck);
    splitQsyMenu->addAction(closeSplitAction);

    QWidget* thresholdRow = new QWidget(splitQsyMenu);
    auto* thresholdLayout = new QHBoxLayout(thresholdRow);
    thresholdLayout->setContentsMargins(12, 4, 12, 4);
    auto* thresholdLabel = new QLabel(
        tr("QSY change threshold to close split:"), thresholdRow);
    auto* thresholdSpin = new QSpinBox(thresholdRow);
    thresholdLabel->setBuddy(thresholdSpin);
    thresholdLayout->addWidget(thresholdLabel);
    thresholdSpin->setObjectName(QStringLiteral("splitQsyThresholdHz"));
    thresholdSpin->setRange(AetherSDR::SplitQsySettings::kMinimumThresholdHz,
                            AetherSDR::SplitQsySettings::kMaximumThresholdHz);
    thresholdSpin->setValue(m_splitQsySettings.thresholdHz);
    thresholdSpin->setSuffix(tr(" Hz"));
    thresholdSpin->setAccessibleName(
        tr("QSY change threshold to close split"));
    thresholdSpin->setAccessibleDescription(
        tr("Enter a frequency change from 1 to 200000 Hz."));
    thresholdLayout->addWidget(thresholdSpin);
    auto* thresholdAction = new QWidgetAction(splitQsyMenu);
    thresholdAction->setDefaultWidget(thresholdRow);
    splitQsyMenu->addAction(thresholdAction);
    thresholdSpin->setEnabled(m_splitQsySettings.closeSplitOnQsy);

    connect(closeSplitCheck, &QCheckBox::toggled, this, [this, thresholdSpin](bool enabled) {
        m_splitQsySettings.closeSplitOnQsy = enabled;
        thresholdSpin->setEnabled(enabled);
    });
    connect(thresholdSpin, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int thresholdHz) {
        m_splitQsySettings.thresholdHz = thresholdHz;
    });

    // ── Monitor TX ───────────────────────────────────────────────────────
    menu.addSeparator();
    QMenu* monitorMenu = menu.addMenu(tr("Monitor TX"));

    // Surface the binding here rather than only in the shortcut editor: this is
    // a hold control, so an operator who finds it in this menu still needs to
    // be told there is nothing to hold until they bind one.
    QString keyText;
    if (auto* act = m_shortcutManager.action(QLatin1String(kSplitMonitorActionId)))
        keyText = act->currentKey.toString(QKeySequence::NativeText);
    QAction* keyRow = monitorMenu->addAction(
        keyText.isEmpty() ? tr("Not bound — set a key in Keyboard Shortcuts")
                          : tr("Hold %1").arg(keyText));
    keyRow->setEnabled(false);
    monitorMenu->addSeparator();

    auto profile = loadSplitAudioProfile();
    using Monitor = AetherSDR::SplitAudioProfile::Monitor;
    auto* group = new QActionGroup(&menu);
    struct { Monitor mode; const char* label; } modes[] = {
        {Monitor::Solo, QT_TR_NOOP("Solo TX frequency")},
        {Monitor::Both, QT_TR_NOOP("Hear both")},
    };
    for (const auto& m : modes) {
        QAction* a = monitorMenu->addAction(tr(m.label));
        a->setCheckable(true);
        a->setChecked(profile.monitor == m.mode);
        group->addAction(a);
        const Monitor mode = m.mode;
        connect(a, &QAction::triggered, this, [this, mode]() {
            // Read-modify-write: the learned half of the profile is not this
            // menu's business and must survive a monitor-mode change.
            auto p = loadSplitAudioProfile();
            p.monitor = mode;
            saveSplitAudioProfile(p);
        });
    }

    // ── The remembered arrangement ───────────────────────────────────────
    menu.addSeparator();
    // Name what is stored, in operating terms. A remembered arrangement the
    // operator cannot see is the difference between a feature and a haunting.
    auto panWord = [this](int pan) {
        if (pan <= 33) return tr("left");
        if (pan >= 67) return tr("right");
        return tr("centre");
    };
    const bool pending = m_splitAudioRecorder.hasPendingLearning();
    QString summaryText;
    if (!profile.hasLearnedState()) {
        summaryText = pending
            ? tr("This split's changes will be remembered when it ends")
            : tr("Nothing remembered yet");
    } else {
        QStringList parts;
        if (profile.hasTxMute)
            parts << (profile.txMuted ? tr("TX muted") : tr("TX unmuted"));
        if (profile.hasTxPan)  parts << tr("TX %1").arg(panWord(profile.txPan));
        if (profile.hasTxGain) parts << tr("TX %1%").arg(profile.txGain);
        if (profile.hasRxPan)  parts << tr("RX %1").arg(panWord(profile.rxPan));
        summaryText = tr("Remembered: %1").arg(parts.join(tr(", ")));
    }
    QAction* summary = menu.addAction(summaryText);
    summary->setEnabled(false);

    QAction* forget = menu.addAction(tr("Forget remembered audio"));
    const bool forgettable = profile.hasLearnedState() || pending;
    forget->setEnabled(forgettable);
    if (!forgettable)
        forget->setStatusTip(tr("Nothing is remembered yet."));
    connect(forget, &QAction::triggered, this, [this]() {
        auto p = loadSplitAudioProfile();
        p.forgetLearnedState();   // keeps the chosen monitor mode
        saveSplitAudioProfile(p);
        // And this split's edits so far, or the split's end would write them
        // straight back. The RX pan is still put back at exit.
        m_splitAudioRecorder.forgetTouched();
        // Let the notice fire again: after a forget the next restore is news.
        m_splitAudioNoticeShown = false;
    });

    menu.exec(globalPos);
    // Keep edits live while the menu is open, but commit the document once.
    if (m_splitQsySettings.toJson() != initialQsySettings) {
        m_splitQsySettings.save();
    }
}


namespace {
// Long enough that the update check does not compete with radio discovery
// and the first connect for the network at launch.
constexpr int kAutomaticUpdateCheckDelayMs = 15000;
} // namespace

void MainWindow::wireUpdateChecker()
{
    m_updateChecker = new UpdateChecker(this);
    connect(m_updateChecker, &UpdateChecker::updateAvailable, this,
            [this](const QString& ver) {
        if (m_titleBar) {
            m_titleBar->setUpdateAvailable(
                UpdateChecker::badgeVersion(ver, QCoreApplication::applicationVersion()));
        }
    });
    connect(m_updateChecker, &UpdateChecker::upToDate, this,
            [this] {
        if (m_titleBar) {
            m_titleBar->setUpdateAvailable({});
        }
    });
    // Results and failures are shown in the Updates window, not in prompts.

    // ANAN-100D port (operator, 01.11): no automatic check against the
    // AetherSDR release feed -- this build is not an AetherSDR release.

    // Build 211 (operator, 07.11): once per start, this fork's own releases.
    // A release tagged "build-N" with N above AETHER_FORK_BUILD puts a link
    // at the right of the status bar; a click opens its page in the browser.
    // Quiet on any failure (offline, rate limit): nothing to show.
    //
    // Build 247 (operator, 10.11): and then every 15 minutes, so a program
    // left running sees a new release too. 4 requests an hour stay far below
    // GitHub's 60/hour for unauthenticated clients. A later check updates the
    // one status-bar link instead of adding another.
    //
    // Build 808 (operator, 26.11: "thousands of programs polling GitHub"):
    // a conditional request. The ETag of the last full answer is kept with
    // the newest release it named (AppSettings ForkRelease*); while nothing
    // changed GitHub answers 304 Not Modified with no body, which by its
    // documentation does not count against the 60/hour limit, and the kept
    // result is used. Only the last 5 releases are asked for.
    const auto checkForkRelease = [this] {
        auto* net = new QNetworkAccessManager(this);
        QNetworkRequest req(QUrl(QStringLiteral(
            "https://api.github.com/repos/Dfinitski/Ater-ugly_fork/releases?per_page=5")));
        req.setRawHeader("Accept", "application/vnd.github+json");
        req.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral(AETHER_FORK_NAME "/%1").arg(AETHER_FORK_BUILD));
        const QString etag = AppSettings::instance().value(QStringLiteral("ForkReleaseETag")).toString();
        if (!etag.isEmpty())
            req.setRawHeader("If-None-Match", etag.toUtf8());
        req.setTransferTimeout(15000);
        QNetworkReply* reply = net->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, net, reply] {
            reply->deleteLater();
            net->deleteLater();
            auto& st = AppSettings::instance();
            const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            int best = 0;
            QString bestName;
            QString bestUrl;
            if (http == 304) {
                // Nothing changed since the kept answer.
                best = st.value(QStringLiteral("ForkReleaseBestBuild"), 0).toInt();
                bestName = st.value(QStringLiteral("ForkReleaseBestName")).toString();
                bestUrl = st.value(QStringLiteral("ForkReleaseBestUrl")).toString();
                qCInfo(lcGui) << "Fork release check: not modified (newest build" << best << ")";
            } else {
                if (reply->error() != QNetworkReply::NoError) {
                    qCInfo(lcGui) << "Fork release check:" << reply->errorString();
                    return;
                }
                const QJsonDocument doc = QJsonDocument::fromJson(reply->read(4 * 1024 * 1024));
                if (!doc.isArray())
                    return;
                static const QRegularExpression tagRe(QStringLiteral("^build-(\\d{1,6})$"));
                static const QString pagePrefix =
                    QStringLiteral("https://github.com/Dfinitski/Ater-ugly_fork/releases/");
                for (const QJsonValue& v : doc.array()) {
                    const QJsonObject o = v.toObject();
                    if (o.value(QStringLiteral("draft")).toBool())
                        continue;
                    const auto m = tagRe.match(o.value(QStringLiteral("tag_name")).toString());
                    const QString url = o.value(QStringLiteral("html_url")).toString();
                    if (!m.hasMatch() || !url.startsWith(pagePrefix))
                        continue;
                    const int build = m.captured(1).toInt();
                    if (build <= best)
                        continue;
                    best = build;
                    bestUrl = url;
                    bestName = o.value(QStringLiteral("name")).toString().simplified().left(80);
                    if (bestName.isEmpty())
                        bestName = QStringLiteral("build %1").arg(build);
                }
                // Kept with the answer's ETag, for the next 304.
                const QString newTag = QString::fromUtf8(reply->rawHeader("ETag"));
                if (newTag.isEmpty())
                    st.remove(QStringLiteral("ForkReleaseETag"));
                else
                    st.setValue(QStringLiteral("ForkReleaseETag"), newTag);
                st.setValue(QStringLiteral("ForkReleaseBestBuild"), best);
                st.setValue(QStringLiteral("ForkReleaseBestName"), bestName);
                st.setValue(QStringLiteral("ForkReleaseBestUrl"), bestUrl);
                st.save();
            }
            if (best <= AETHER_FORK_BUILD || bestUrl.isEmpty()) {
                qCInfo(lcGui) << "Fork release check: build" << AETHER_FORK_BUILD << "is the newest";
                return;
            }
            qCInfo(lcGui) << "Fork release check: newer release" << bestName << bestUrl;
            const QString linkHtml = QStringLiteral("<a href=\"%1\" style=\"color:#4fc3f7;\">%2</a>")
                                         .arg(bestUrl.toHtmlEscaped(),
                                              tr("New release: %1").arg(bestName).toHtmlEscaped());
            if (auto* shown = statusBar()->findChild<QLabel*>(QStringLiteral("forkNewReleaseLink"))) {
                shown->setText(linkHtml);   // an earlier check's link: newest release now
                return;
            }
            auto* link = new QLabel(statusBar());
            link->setObjectName(QStringLiteral("forkNewReleaseLink"));
            link->setTextFormat(Qt::RichText);
            link->setText(linkHtml);
            link->setToolTip(tr("Open the release page in the browser"));
            link->setCursor(Qt::PointingHandCursor);
            link->setContentsMargins(6, 0, 6, 0);
            connect(link, &QLabel::linkActivated, this, [](const QString& href) {
                const QUrl u(href);
                if (u.scheme() == QLatin1String("https") && u.host() == QLatin1String("github.com"))
                    QDesktopServices::openUrl(u);
            });
            statusBar()->addPermanentWidget(link);
        });
    };
    QTimer::singleShot(8000, this, checkForkRelease);
    auto* forkReleaseTimer = new QTimer(this);
    forkReleaseTimer->setObjectName(QStringLiteral("forkReleaseCheckTimer"));
    forkReleaseTimer->setInterval(15 * 60 * 1000);
    connect(forkReleaseTimer, &QTimer::timeout, this, checkForkRelease);
    forkReleaseTimer->start();
}

void MainWindow::restoreKnownUpdate()
{
    // ANAN-100D port (operator, 01.11): no AetherSDR update badge -- this
    // build is not an AetherSDR release (see wireUpdateChecker()).
}

void MainWindow::showUpdatesWindow(bool checkNow)
{
    // A CanonWindow (style guide, RFC #6226): created or raised directly.
    if (!m_updatesWindow) {
        auto* w = new UpdatesWindow(m_updateChecker, &m_radioModel, this);
        w->setAttribute(Qt::WA_DeleteOnClose);
        connect(w, &UpdatesWindow::badgeChanged, this, [this](const QString& version) {
            if (m_titleBar) {
                m_titleBar->setUpdateAvailable(version);
            }
        });
        connect(w, &UpdatesWindow::automaticCheckToggled, this, &MainWindow::setAutomaticUpdateCheck);
        m_updatesWindow = w;
    }
    if (checkNow) {
        // Through the window, so an open one shows the check starting.
        m_updatesWindow->checkNow();
    }
    m_updatesWindow->show();
    m_updatesWindow->raise();
    m_updatesWindow->activateWindow();
}

void MainWindow::setAutomaticUpdateCheck(bool on)
{
    // One handler for the Help toggle and the window's Check daily box, so
    // the two never disagree. The toggle governs the badge too: off retires
    // it, and on brings a known update back at once when the daily wait
    // skips the request.
    UpdateChecker::setCheckOnStartup(on);
    if (m_autoUpdateAction) {
        const QSignalBlocker block(m_autoUpdateAction);
        m_autoUpdateAction->setChecked(on);
    }
    if (m_updatesWindow) {
        m_updatesWindow->setAutomaticCheck(on);
    }
    if (!on) {
        if (m_titleBar) {
            m_titleBar->setUpdateAvailable({});
        }
    } else if (!m_updateChecker->checkAutomaticallyIfDue()) {
        restoreKnownUpdate();
    }
}
} // namespace AetherSDR
