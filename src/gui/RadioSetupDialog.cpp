#include "FramelessMessageBox.h"
#include "core/DroopCalibration.h"
// The ANAN Front End page's ONE ANAN dependency. Tagged ui-support precisely so
// a setup page may include it; the family's protocol header is vendor(anan) and
// must not be included above the radio seam (tools/check_engine_boundary.py's
// EB3 ratchet refuses it), which is why the rate list is reached through this
// header rather than from the wire code.
#include "RadioSetupDialog.h"
#include "RadioTabBar.h"   // build 1093
#include "models/BandPlanManager.h"
#include "SerialPortCombo.h"
#include "models/CwDecodeSettings.h"
#include "core/backends/anan/P2Protocol.h"
#include "core/backends/anan/AnanPureSignal.h"
#include "core/backends/anan/AnanUiState.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "RttyDecodeSettings.h"
#include "ScopedChildWidget.h"
#include "GuardedSlider.h"
#include "MixerControlAvailability.h"
#include "ComboStyle.h"
#include "DocsLinks.h"
#include "SliceColorManager.h"
#include "models/RadioModel.h"
#include "models/XvtrPolicy.h"
#include "core/AppSettings.h"
#include "core/AutomationBridgeSettings.h"
#ifdef HAVE_HIDAPI
#include "core/HidEncoderManager.h"
#endif
#include "core/backends/anan/AnanDiscovery.h"  // client-side nickname store
#include "core/backends/hl2/Hl2FreqCal.h"     // manual frequency calibration (Calibration page)
#include "core/NetworkSettings.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/LogManager.h"
#include "core/PeripheralSettings.h"
#include <QApplication>
#include <QHash>
#include <QHostAddress>
#include <QAbstractSocket>
#include <QPair>
#include <QAbstractItemView>
#include <QLocale>
#include <QSysInfo>
#include "core/AudioEngine.h"
#ifdef HAVE_SERIALPORT
#include "core/SerialPortController.h"
#include "core/FlexControlManager.h"
#include <QSerialPortInfo>
#endif
#include "core/TgxlConnection.h"
#include "core/PgxlConnection.h"
#include "core/AcomConnection.h"
#include "core/LpMeterConnection.h"
#include "core/SpeConnection.h"
#include "core/VkampConnection.h"
#include "core/RfkitConnection.h"
#include "core/backends/flex/WanConnection.h"   // PinnedCertInfo + WanCertCache (#2951)
#include "core/CallsignLookupService.h"
#include "core/QrzLookupSettings.h"
#include "core/UlanziDialMappings.h"
#include "models/AntennaGeniusModel.h"
#include "PeripheralAuthStore.h"
#include "core/PeripheralRemovalGuard.h"
#include "PeripheralAuthConnectFlow.h"

#include <QCloseEvent>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QSpacerItem>
#include <QGroupBox>
#include <QFrame>
#include <QHeaderView>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QSlider>
#include <QComboBox>
#include <QSpinBox>
#include "AnanRatedPower.h"
#include <QCheckBox>
#include <QDoubleValidator>
#include <QTimer>
#include <QElapsedTimer>
#include <QVector>
#include <QDesktopServices>
#include <QUrl>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QStandardPaths>
#include <QFileInfo>
#include <QMessageBox>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QInputDialog>
#include <QColorDialog>
#include <QRadioButton>
#include <QProgressBar>
#include <QProcess>
#include <QAccessible>
#include <QListWidget>
#include <QMenu>
#include <QStackedWidget>
#include <QStyle>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QScrollArea>
#include <QScrollBar>
#include <QPoint>
#include <QHostAddress>
#include <QClipboard>
#include <QDebug>
#include <QGuiApplication>
#include <QPainter>
#include <QRandomGenerator>
#include <QPaintEvent>
#include <QPointer>
#include <QScreen>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QToolButton>
#include <QTreeWidget>
#include <QMouseEvent>
#include <QAction>
#include <QKeySequence>
#include <limits>

#include <algorithm>
#include <cmath>
#include <array>
#include <functional>
#include <memory>
#include <utility>
#include "core/ThemeManager.h"
#include "RadioSetupDialogCommon.h"
#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "FramelessResizer.h"
#include "ThemedImageCache.h"

namespace AetherSDR {
using SetupField = RadioSetupRequest::Field;
using XvtrField = TransverterRequest::Field;
using UsbField = UsbCableRequest::Field;

// Every radio-reported value label in this dialog comes from here so they are
// identical (#5507, #5857): the canon sheet styles the Value tone, and a
// disabled value takes the unavailable color with it.
static QLabel* makeValueLabel(const QString& text)
{
    auto* label = new QLabel(text);
    setTone(label, Tone::Value);
    return label;
}

static constexpr int kInfoLeftLabelWidth = 112;
// Room for the right column's longest caption ("Licensed version:") and no
// more, so its fields keep their width.
static constexpr int kInfoRightLabelWidth = 128;

// Hide/show a navigation row only when its state changes; returns whether it
// did. Pair with settleNavigationLayout() once per handler. Re-hiding hidden
// rows on every status message kept a delayed layout pending; on macOS
// QAccessibleTableCell::state() then ran QTreeView::doItemsLayout() from inside
// the cell, whose TableModelChanged freed the running cell (Qt 6.8.3: SIGSEGV
// in QAbstractScrollArea::viewport()).
static bool setNavigationItemHidden(QTreeWidgetItem* item, bool hidden)
{
    if (!item || item->isHidden() == hidden) {
        return false;
    }
    item->setHidden(hidden);
    return true;
}

// Settle the navigation tree's layout on our own call stack once a handler has
// changed rows, so nothing is left pending for an accessibility query to run
// re-entrantly. One layout per handler, not one per row: Qt coalesced the
// delayed layouts before, and each synchronous layout tears down and rebuilds
// every accessible cell interface.
static void settleNavigationLayout(QTreeWidget* tree, bool changed)
{
    if (changed && tree) {
        tree->doItemsLayout();
    }
}

// Wrap a tab page in a vertical QScrollArea so tabs whose stacked groups exceed
// the dialog's visible height (Themes, Audio, Filters, Peripherals on small or
// high-DPI displays) get a vertical scrollbar instead of forcing the dialog
// past the screen edge (#3345). setWidgetResizable(true) keeps horizontal
// expansion intact and hides the scrollbar when content already fits — users
// on wide screens see no visual change.
// A push button takes the width its text needs, never its row's. Qt's default
// horizontal policy (Minimum) lets a button grow to fill a grid cell or a
// stretched row; this turns that default to Fixed on every button of a page,
// including buttons added later (a KiwiSDR row, a transverter tab), by
// re-running on each layout request. A button given any other policy, or a
// fixed width, is left alone.
// ANAN-100D port: the category headers (RADIO, RECEIVE & TRANSMIT, ...) are
// labels, not pages. A click on one used to make currentItemChanged hop to a
// neighbouring page, and a double-click collapsed the group. Swallow every
// mouse press/release/double-click that lands on a top-level item.
class NavigationHeaderClickBlocker : public QObject {
public:
    explicit NavigationHeaderClickBlocker(QTreeWidget* tree)
        : QObject(tree), m_tree(tree)
    {
        tree->viewport()->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick: {
            auto* me = static_cast<QMouseEvent*>(event);
            if (QTreeWidgetItem* item = m_tree->itemAt(me->position().toPoint())) {
                if (!item->parent()) {
                    return true;
                }
            }
            break;
        }
        default:
            break;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QTreeWidget* m_tree;
};

class ButtonsFitContent : public QObject {
public:
    explicit ButtonsFitContent(QWidget* page) : QObject(page), m_page(page)
    {
        fit();
        page->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_page && event->type() == QEvent::LayoutRequest) {
            fit();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void fit()
    {
        fitButtons();
        // With buttons at their own width, a grid or a row with nothing left
        // that can grow would spread its spare width between its columns and
        // push related buttons apart. Give that width to the end instead, so
        // the contents pack to the left as they read. A layout that can grow
        // (a field, a slider), or that already has its own stretch, is left
        // as it was.
        packLayout(m_page->layout());
        for (QWidget* child : m_page->findChildren<QWidget*>()) {
            packLayout(child->layout());
        }
    }

    void packLayout(QLayout* layout)
    {
        if (!layout || layout->property("rsPacked").toBool()) {
            return;
        }
        for (int i = 0; i < layout->count(); ++i) {
            packLayout(layout->itemAt(i)->layout());
        }
        if (canGrowHorizontally(layout)) {
            return;
        }
        if (auto* grid = qobject_cast<QGridLayout*>(layout)) {
            for (int c = 0; c < grid->columnCount(); ++c) {
                if (grid->columnStretch(c) > 0) {
                    return;
                }
            }
            layout->setProperty("rsPacked", true);
            // Side-by-side caption: value pairs share the width: each value
            // column takes an equal part of it, so every pair starts its own
            // column across the page and a caption stays beside its value.
            if (isPairGrid(grid)) {
                for (int c = 1; c < grid->columnCount(); c += 2) {
                    grid->setColumnStretch(c, 1);
                }
                // A value keeps its own width at the left of its wider cell.
                for (int i = 0; i < grid->count(); ++i) {
                    QLayoutItem* item = grid->itemAt(i);
                    if (!qobject_cast<QLabel*>(item->widget())
                        && !(item->alignment() & Qt::AlignHorizontal_Mask)) {
                        item->setAlignment(item->alignment() | Qt::AlignLeft);
                    }
                }
                grid->invalidate();
                return;
            }
            // A real spacer, not a stretch on an empty column: QGridLayout
            // gives no width to a column with nothing in it.
            grid->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum),
                          0, grid->columnCount());
        } else if (auto* box = qobject_cast<QBoxLayout*>(layout)) {
            if (box->direction() != QBoxLayout::LeftToRight) {
                return;
            }
            for (int i = 0; i < box->count(); ++i) {
                if (box->stretch(i) > 0) {
                    return;
                }
            }
            layout->setProperty("rsPacked", true);
            box->addStretch(1);
        }
    }

    // Two or more caption: value pairs side by side: an even number of
    // columns, at least four, and at the start of every even column a caption
    // (a QLabel), nothing, or a value spanning the caption's place as well.
    static bool isPairGrid(QGridLayout* grid)
    {
        const int columns = grid->columnCount();
        if (columns < 4 || columns % 2 != 0) {
            return false;
        }
        for (int i = 0; i < grid->count(); ++i) {
            int row = 0, column = 0, rowSpan = 0, columnSpan = 0;
            grid->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
            QLayoutItem* item = grid->itemAt(i);
            if (column % 2 == 0 && columnSpan < 2 && !qobject_cast<QLabel*>(item->widget())) {
                return false;
            }
        }
        return true;
    }

    // Whether anything in `layout` really takes more width: an expanding
    // widget that is not held to one width (a field given setFixedWidth keeps
    // its Expanding policy), or an expanding spacer.
    static bool canGrowHorizontally(QLayout* layout)
    {
        for (int i = 0; i < layout->count(); ++i) {
            QLayoutItem* item = layout->itemAt(i);
            if (QWidget* w = item->widget()) {
                if (w->isHidden() || w->maximumWidth() <= w->minimumWidth()) {
                    continue;
                }
                // A plain container (a field with its buttons) grows when
                // what it holds does.
                if ((w->sizePolicy().expandingDirections() & Qt::Horizontal)
                    || (w->layout() && !qobject_cast<QGroupBox*>(w)
                        && canGrowHorizontally(w->layout()))) {
                    return true;
                }
            } else if (QLayout* inner = item->layout()) {
                if (canGrowHorizontally(inner)) {
                    return true;
                }
            } else if (item->expandingDirections() & Qt::Horizontal) {
                return true;
            }
        }
        return false;
    }

    void fitButtons()
    {
        for (QPushButton* button : m_page->findChildren<QPushButton*>()) {
            QSizePolicy policy = button->sizePolicy();
            if (policy.horizontalPolicy() == QSizePolicy::Minimum) {
                policy.setHorizontalPolicy(QSizePolicy::Fixed);
                button->setSizePolicy(policy);
                // A fixed button in a wider cell would center; it starts at
                // the cell's left edge like the field beside it would.
                if (QWidget* parent = button->parentWidget()) {
                    alignLeftIfUnset(parent->layout(), button);
                }
            }
        }
    }

    static bool alignLeftIfUnset(QLayout* layout, QWidget* widget)
    {
        if (!layout) {
            return false;
        }
        for (int i = 0; i < layout->count(); ++i) {
            QLayoutItem* item = layout->itemAt(i);
            if (item->widget() == widget) {
                if (!(item->alignment() & Qt::AlignHorizontal_Mask)) {
                    item->setAlignment(item->alignment() | Qt::AlignLeft);
                    layout->invalidate();
                }
                return true;
            }
            if (alignLeftIfUnset(item->layout(), widget)) {
                return true;
            }
        }
        return false;
    }

    QWidget* m_page;
};

static QWidget* wrapTabInScrollArea(QWidget* content)
{
    new ButtonsFitContent(content);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    return scroll;
}

static QString displayOrDash(const QString& value)
{
    const QString trimmed = value.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("—") : trimmed;
}

static QString radioSerialNumber(const RadioModel* model)
{
    if (!model) {
        return QStringLiteral("—");
    }
    return displayOrDash(model->chassisSerial().isEmpty()
                             ? model->serial()
                             : model->chassisSerial());
}

static QString prefixedVersion(const QString& version)
{
    const QString trimmed = version.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("—");
    }
    if (trimmed.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        return trimmed;
    }
    return QStringLiteral("v%1").arg(trimmed);
}

static QString radioOptionsText(const RadioModel* model)
{
    if (!model) {
        return QStringLiteral("—");
    }

    QStringList options;
    for (const QString& rawOption : model->radioOptions().split(
             QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString option = rawOption.trimmed();
        if (option.compare(QLatin1String("GPS"), Qt::CaseInsensitive) != 0) {
            options.append(option);
        }
    }
    if (model->hasGpsSetupHardware()) {
        options.prepend(QStringLiteral("GPS"));
    }
    if (options.isEmpty() && model->amplifier().present()) {
        options.append(QStringLiteral("PGXL"));
    }
    return options.isEmpty() ? QStringLiteral("—") : options.join(QStringLiteral(", "));
}

static void showCopiedPopup(QWidget* anchor);

static constexpr int kCopyButtonSize = 20;

class CopyValueButton final : public QToolButton {
public:
    explicit CopyValueButton(QString fieldName,
                             std::function<QString()> valueProvider,
                             QWidget* parent = nullptr)
        : QToolButton(parent),
          m_fieldName(std::move(fieldName)),
          m_valueProvider(std::move(valueProvider))
    {
        setAutoRaise(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::TabFocus);
        setFixedSize(kCopyButtonSize, kCopyButtonSize);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setStyleSheet(
            "QToolButton { background: transparent; border: 0; padding: 0; margin: 0; }"
            "QToolButton:focus { outline: none; }");
        resetToolTip();
        setAccessibleName(toolTip());

        connect(this, &QToolButton::clicked, this, [this] {
            if (!m_valueProvider) {
                return;
            }

            const QString text = m_valueProvider().trimmed();
            if (text.isEmpty() || text == QStringLiteral("—")) {
                return;
            }

            if (QClipboard* clipboard = QGuiApplication::clipboard()) {
                clipboard->setText(text);
            }

            showCopiedPopup(this);
        });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const bool hasCopyableValue = [this] {
            if (!m_valueProvider) return false;
            const QString text = m_valueProvider().trimmed();
            return !text.isEmpty() && text != QStringLiteral("—");
        }();

        if (hasCopyableValue && (underMouse() || hasFocus())) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(255, 255, 255, 16));
            painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 3, 3);
        }

        const auto& theme = ThemeManager::instance();
        QColor stroke = theme.color(QStringLiteral("color.canon.muted"));
        if (!hasCopyableValue) {
            stroke = theme.color(QStringLiteral("color.canon.line"));
        } else if (isDown()) {
            stroke = theme.color(QStringLiteral("color.canon.cyan"));
        } else if (underMouse() || hasFocus()) {
            stroke = theme.color(QStringLiteral("color.canon.ink"));
        }

        painter.setPen(QPen(stroke, 1.25));
        painter.setBrush(Qt::NoBrush);

        const qreal left = (width() - 16.0) / 2.0;
        const qreal top = (height() - 16.0) / 2.0;
        const QRectF back(left + 3.0, top + 1.5, 8.5, 11.0);
        const QRectF front(left + 5.5, top + 4.0, 8.5, 11.0);

        painter.drawRoundedRect(back, 1.5, 1.5);
        painter.fillRect(front.adjusted(0.8, 0.8, -0.8, -0.8), theme.color(QStringLiteral("color.canon.raised")));
        painter.drawRoundedRect(front, 1.5, 1.5);
    }

private:
    void resetToolTip()
    {
        setToolTip(QStringLiteral("Copy %1").arg(m_fieldName));
    }

    QString m_fieldName;
    std::function<QString()> m_valueProvider;
};

static QWidget* makeCopyableValueLabel(const QString& fieldName, QLabel* valueLabel)
{
    auto* wrapper = new QWidget;
    auto* layout = new QHBoxLayout(wrapper);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valueLabel->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Preferred);
    layout->addWidget(valueLabel);
    layout->addStretch(1);
    layout->addWidget(new CopyValueButton(fieldName, [valueLabel] {
        return valueLabel->text();
    }, wrapper));

    return wrapper;
}

static void showCopiedPopup(QWidget* anchor)
{
    if (!anchor) {
        return;
    }

    auto* popup = new QLabel(QStringLiteral("Copied"), nullptr,
                             Qt::ToolTip | Qt::FramelessWindowHint);
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setAttribute(Qt::WA_ShowWithoutActivating);
    // A top-level popup, outside the window's canon sheet: canon tokens directly.
    AetherSDR::ThemeManager::instance().applyStyleSheet(popup, "QLabel { background: {{color.canon.raised}}; border: 1px solid {{color.canon.lineHi}};"
        " border-radius: 4px; color: {{color.canon.ink}}; font-size: 11px;"
        " font-weight: bold; padding: 4px 8px; }");
    popup->adjustSize();

    const QPoint globalCenter = anchor->mapToGlobal(anchor->rect().center());
    const QSize popupSize = popup->sizeHint();
    QPoint pos(globalCenter.x() - popupSize.width() / 2,
               globalCenter.y() - anchor->height() / 2 - popupSize.height() - 6);

    QRect screenRect;
    if (auto* screen = anchor->screen()) {
        screenRect = screen->availableGeometry();
    } else if (auto* primary = QGuiApplication::primaryScreen()) {
        screenRect = primary->availableGeometry();
    }
    if (screenRect.isValid()) {
        pos.setX(std::clamp(pos.x(), screenRect.left(),
                            screenRect.right() - popupSize.width()));
        if (pos.y() < screenRect.top()) {
            pos.setY(globalCenter.y() + anchor->height() / 2 + 6);
        }
    }

    popup->move(pos);
    popup->show();
    QTimer::singleShot(1000, popup, &QLabel::close);
}

// A status line that takes no room while it has nothing to say.
static void setShownText(QLabel* label, const QString& text)
{
    label->setText(text);
    label->setVisible(!text.isEmpty());
}

static QWidget* makeInfoField(const QString& labelText, QWidget* valueWidget,
                              int labelWidth = kInfoLeftLabelWidth)
{
    auto* wrapper = new QWidget;
    auto* layout = new QHBoxLayout(wrapper);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto* label = new QLabel(labelText);
    applyLabelStyle(label);
    label->setFixedWidth(labelWidth);
    layout->addWidget(label);
    if (qobject_cast<QAbstractButton*>(valueWidget) || valueWidget->property("rsChip").isValid()) {
        // A button or a status chip takes its text's width, at the left.
        layout->addWidget(valueWidget);
        layout->addStretch(1);
        return wrapper;
    }
    QSizePolicy policy = valueWidget->sizePolicy();
    if (policy.horizontalPolicy() != QSizePolicy::Fixed) {
        policy.setHorizontalPolicy(QSizePolicy::Expanding);
        valueWidget->setSizePolicy(policy);
    }
    layout->addWidget(valueWidget, 1);
    // The copy column of the fields above and below: a field ends where their
    // values do, rather than running under their copy buttons.
    layout->addSpacing(kCopyButtonSize);

    return wrapper;
}

static QWidget* makeCopyableInfoField(const QString& fieldName, const QString& labelText,
                                      QLabel* valueLabel, int labelWidth = kInfoLeftLabelWidth)
{
    auto* wrapper = new QWidget;
    auto* layout = new QHBoxLayout(wrapper);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto* label = new QLabel(labelText);
    applyLabelStyle(label);
    label->setFixedWidth(labelWidth);
    layout->addWidget(label);

    valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valueLabel->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Preferred);
    layout->addWidget(valueLabel, 1);
    layout->addWidget(new CopyValueButton(fieldName, [valueLabel] {
        return valueLabel->text();
    }, wrapper));

    return wrapper;
}

static constexpr const char* kSuppressAudioDeviceNotificationsKey =
    "SuppressAudioDeviceNotifications";

static QString normalizedOscillatorValue(QString value)
{
    value = value.trimmed().toLower();
    return value == "ext" ? QStringLiteral("external") : value;
}

static QString oscillatorSourceLabel(const QString& value)
{
    const QString normalized = normalizedOscillatorValue(value);
    if (normalized == "auto") return QStringLiteral("Auto");
    if (normalized == "external") return QStringLiteral("External 10 MHz");
    if (normalized == "gpsdo") return QStringLiteral("GPSDO");
    if (normalized == "tcxo") return QStringLiteral("TCXO");
    return value.trimmed().isEmpty() ? QStringLiteral("Unknown") : value.toUpper();
}

static QString oscillatorStatusText(const RadioModel* model)
{
    const QString setting = normalizedOscillatorValue(model->oscSetting());
    const QString state = normalizedOscillatorValue(model->oscState());
    if (state.isEmpty())
        return QStringLiteral("Waiting for oscillator status");

    QString text;
    if (setting == "auto" && state != "auto") {
        text = QStringLiteral("Auto -> %1").arg(oscillatorSourceLabel(state));
    } else if (!setting.isEmpty() && setting != state && state != "auto") {
        text = QStringLiteral("%1 -> %2")
                   .arg(oscillatorSourceLabel(setting), oscillatorSourceLabel(state));
    } else {
        text = oscillatorSourceLabel(state);
    }

    text += model->oscLocked() ? QStringLiteral(" Locked")
                               : QStringLiteral(" Unlocked");
    if (state == "external" && !model->extPresent())
        text += QStringLiteral(" (not detected)");
    return text;
}

static Tone oscillatorStatusTone(const RadioModel* model)
{
    if (normalizedOscillatorValue(model->oscState()).isEmpty())
        return Tone::Hint;
    return model->oscLocked() ? Tone::Ok : Tone::Error;
}

static void addOscillatorChoice(QComboBox* combo, const QString& label,
                                const QString& value)
{
    if (combo->findData(value) < 0)
        combo->addItem(label, value);
}

static void refreshOscillatorSourceCombo(QComboBox* combo, const RadioModel* model,
                                         const QString& preferred = {})
{
    const QString current = normalizedOscillatorValue(
        preferred.isEmpty() ? combo->currentData().toString() : preferred);
    const QString setting = normalizedOscillatorValue(model->oscSetting());
    const QString state = normalizedOscillatorValue(model->oscState());
    const bool hasOscillatorStatus = !state.isEmpty();

    auto shouldKeep = [&](const QString& value) {
        return current == value || setting == value || state == value;
    };

    combo->clear();
    addOscillatorChoice(combo, QStringLiteral("Auto"), QStringLiteral("auto"));
    if (hasOscillatorStatus || model->tcxoPresent() || shouldKeep(QStringLiteral("tcxo")))
        addOscillatorChoice(combo, QStringLiteral("TCXO"), QStringLiteral("tcxo"));
    if (model->gpsdoPresent() || shouldKeep(QStringLiteral("gpsdo")))
        addOscillatorChoice(combo, QStringLiteral("GPSDO"), QStringLiteral("gpsdo"));
    if (hasOscillatorStatus || model->extPresent() || shouldKeep(QStringLiteral("external")))
        addOscillatorChoice(combo, QStringLiteral("External 10 MHz"),
                            QStringLiteral("external"));

    const QString desired = setting.isEmpty() ? current : setting;
    int idx = combo->findData(desired);
    if (idx < 0) idx = combo->findData(current);
    if (idx < 0) idx = combo->findData(QStringLiteral("auto"));
    if (idx >= 0) combo->setCurrentIndex(idx);
}

// The style guide's canon vocabulary (RFC #6226), as Network Diagnostics uses
// it for the same search / navigation / page shape: transparent over
// CanonWindow's ground except the surfaces that carry content. The navigation
// list and the group boxes are cards, fields sit on control, and section
// titles and focus are cyan. Every page is styled here; widgets carry a role
// (RadioSetupDialogCommon.h) rather than a sheet of their own.
// ANAN fork build 1229 (operator, 30.12: "every slider in the settings has a
// defect on top of its knob"): the handle was 14 px wide and 16 px tall (a 6 px
// groove with -5 px margins), the round corners of 7 px leaving it flat on
// top and clipped by the slider's own height. Now a 14 px circle (-4 px
// margins) and the slider at least 16 px tall.
static constexpr const char* kRadioSetupStyle = R"(
QWidget {
    color: {{color.canon.inkSoft}};
    background: transparent;
}
QLabel {
    background: transparent;
}
QLabel:disabled,
QCheckBox:disabled,
QRadioButton:disabled {
    color: {{color.control.unavailable}};
}
QLabel[rsTone="caption"] {
    color: {{color.canon.inkSoft}};
    font-size: 12px;
}
QLabel[rsTone="value"] {
    color: {{color.canon.ink}};
    font-size: 12px;
    font-weight: 700;
}
QLabel[rsTone="hint"] {
    color: {{color.canon.muted}};
    font-size: 11px;
}
QLabel[rsTone="heading"] {
    color: {{color.canon.cyan}};
    font-size: 12px;
    font-weight: 700;
}
QLabel[rsTone="title"] {
    color: {{color.canon.ink}};
    font-size: 20px;
    font-weight: 700;
}
QLabel[rsTone="accent"] {
    color: {{color.canon.cyan}};
    font-size: 11px;
}
QLabel[rsTone="ok"] {
    color: {{color.accent.success}};
    font-size: 11px;
}
QLabel[rsTone="warn"] {
    color: {{color.accent.warning}};
    font-size: 11px;
}
QLabel[rsTone="error"] {
    color: {{color.accent.danger}};
    font-size: 11px;
}
QLabel[rsTone="value"]:disabled,
QLabel[rsTone="caption"]:disabled,
QLabel[rsTone="hint"]:disabled {
    color: {{color.control.unavailable}};
}
QLabel[rsChip="off"],
QLabel[rsChip="on"] {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 4px 10px;
    font-weight: 600;
}
QLabel[rsChip="on"] {
    color: {{color.canon.ink}};
    background: {{color.toggle.success.background.checked}};
    border-color: {{color.toggle.success.border.checked}};
}
QLineEdit#radioSetupSearch {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 8px;
    padding: 8px 11px;
    font-size: 13px;
}
QLineEdit#radioSetupSearch:focus {
    border-color: {{color.canon.aqua}};
}
QTreeWidget#radioSetupNavigation {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
    padding: 6px;
    outline: none;
}
QTreeWidget#radioSetupNavigation::branch {
    image: none;
    border-image: none;
    background: transparent;
}
QTreeWidget#radioSetupNavigation::branch:selected,
QTreeWidget#radioSetupNavigation::branch:hover {
    background: {{color.canon.nested}};
}
QTreeWidget#radioSetupNavigation::item {
    min-height: 28px;
    padding: 2px 9px;
    border-radius: 6px;
}
QTreeWidget#radioSetupNavigation::item:selected {
    color: {{color.canon.onAccent}};
    background: {{color.canon.cyan}};
}
QTreeWidget#radioSetupNavigation::item:hover:!selected {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
/* A group's title is a heading on its own line above the box, in line with
   the box's left edge and a few pixels clear of it, as a section heading
   (Add Receiver) is above its box; not a label cut into the top border. */
QGroupBox {
    color: {{color.canon.cyan}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    margin-top: 24px;
    padding-top: 0px;
    font-weight: 700;
}
QGroupBox::title {
    subcontrol-origin: margin;
    subcontrol-position: top left;
    left: 1px;
    top: 0px;
    padding: 0;
}
QGroupBox QGroupBox {
    background: {{color.canon.nested}};
}
QPushButton {
    color: {{color.canon.cyan}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 4px 10px;
    font-weight: 600;
}
QPushButton:hover {
    background: {{color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:checked {
    color: {{color.canon.ink}};
    background: {{color.toggle.success.background.checked}};
    border-color: {{color.toggle.success.border.checked}};
}
QPushButton[rsButton="select"]:checked {
    color: {{color.canon.onAccent}};
    background: {{color.canon.cyan}};
    border-color: {{color.canon.cyan}};
}
QPushButton[rsButton="mute"]:checked,
QPushButton[rsButton="danger"] {
    color: {{color.accent.danger}};
    background: {{color.toggle.footer.danger.background.checked}};
    border-color: {{color.accent.danger}};
}
QPushButton[rsButton="danger"]:hover {
    background: {{color.toggle.footer.danger.background.hover}};
}
QPushButton[rsButton="success"] {
    color: {{color.accent.success}};
    background: {{color.toggle.footer.success.background.checked}};
    border-color: {{color.accent.success}};
}
QPushButton[rsButton="success"]:hover {
    background: {{color.toggle.footer.success.background.hover}};
}
/* Unavailable reads the same checked or not: an engaged Mute on a radio that
   cannot mute shows no engaged red (theme-style-guide.md, Three-state
   controls). */
QPushButton:disabled,
QPushButton:checked:disabled,
QPushButton[rsButton="mute"]:checked:disabled,
QPushButton[rsButton="select"]:checked:disabled,
QPushButton[rsButton="danger"]:disabled,
QPushButton[rsButton="success"]:disabled {
    color: {{color.control.unavailable}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QLineEdit,
QSpinBox,
QDoubleSpinBox,
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 3px 6px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QLineEdit:focus,
QSpinBox:focus,
QDoubleSpinBox:focus,
QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QLineEdit:disabled,
QSpinBox:disabled,
QDoubleSpinBox:disabled,
QComboBox:disabled {
    color: {{color.control.unavailable}};
    border-color: {{color.canon.line}};
}
QLineEdit[readOnly="true"] {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
}
QComboBox QAbstractItemView,
QMenu {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QMenu::item:selected {
    color: {{color.canon.onAccent}};
    background: {{color.canon.cyan}};
}
QMenu::item:disabled {
    color: {{color.control.unavailable}};
}
QCheckBox,
QRadioButton {
    background: transparent;
    color: {{color.canon.inkSoft}};
    spacing: 8px;
}
QSlider::groove:horizontal {
    background: {{color.canon.control}};
    height: 6px;
    border-radius: 3px;
}
QSlider::sub-page:horizontal {
    background: {{color.canon.cyan}};
    border-radius: 3px;
}
QSlider::handle:horizontal {
    background: {{color.canon.ink}};
    width: 14px;
    margin: -4px 0;
    border-radius: 7px;
}
QSlider:horizontal {
    min-height: 16px;
}
QSlider::groove:horizontal:disabled,
QSlider::sub-page:horizontal:disabled {
    background: {{color.canon.nested}};
}
QSlider::handle:horizontal:disabled {
    background: {{color.control.unavailable}};
}
QProgressBar {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    text-align: center;
    font-size: 11px;
}
QProgressBar::chunk {
    background: {{color.canon.cyan}};
    border-radius: 3px;
}
QListWidget,
QTableWidget,
QPlainTextEdit,
QTextEdit {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
    selection-background-color: {{color.canon.control}};
    selection-color: {{color.canon.ink}};
}
QTableWidget {
    gridline-color: {{color.canon.line}};
}
QHeaderView::section {
    color: {{color.canon.cyan}};
    background: {{color.canon.raised}};
    border: none;
    border-bottom: 1px solid {{color.canon.line}};
    padding: 4px 6px;
    font-weight: 700;
}
QTabWidget::pane {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    top: -1px;
}
QTabBar::tab {
    color: {{color.canon.muted}};
    background: transparent;
    border: none;
    border-bottom: 2px solid transparent;
    padding: 5px 12px;
    font-weight: 600;
}
QTabBar::tab:hover {
    color: {{color.canon.ink}};
}
QTabBar::tab:selected {
    color: {{color.canon.cyan}};
    border-bottom-color: {{color.canon.cyan}};
}
QFrame#kiwiAntennaRow {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
}
QScrollArea,
QScrollArea > QWidget > QWidget,
QStackedWidget,
QSplitter::handle {
    background: transparent;
    border: none;
}
)";

// A spin box with a styled frame draws its steppers from the sheet or not at
// all: without these rules Qt falls back to two specks. Each stepper is a
// column at the field's right with a painted triangle in the canon ink,
// regenerated per theme like the combo arrow (ComboStyle.h). Left out if an
// arrow could not be written, so the field keeps Qt's own.
static QString spinArrowRules()
{
    const QColor color = ThemeManager::instance().color(QStringLiteral("color.canon.inkSoft"));
    const QString key = color.name(QColor::HexRgb).remove(QLatin1Char('#'));
    auto arrow = [&](const QString& name, bool up) {
        return themedImagePath(QStringLiteral("spin-arrows"), name, key, QSize(8, 5), 1,
                               [color, up](QPainter& p) {
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            const QPointF upTri[] = {{0, 5}, {8, 5}, {4, 0}};
            const QPointF downTri[] = {{0, 0}, {8, 0}, {4, 5}};
            p.drawPolygon(up ? upTri : downTri, 3);
        });
    };
    const QString up = arrow(QStringLiteral("up"), true);
    const QString down = arrow(QStringLiteral("down"), false);
    if (up.isEmpty() || down.isEmpty()) {
        return {};
    }
    return QStringLiteral(
        "QSpinBox, QDoubleSpinBox { padding-right: 16px; }"
        "QSpinBox::up-button, QDoubleSpinBox::up-button,"
        " QSpinBox::down-button, QDoubleSpinBox::down-button {"
        " subcontrol-origin: border; width: 16px; border: none;"
        " border-left: 1px solid {{color.canon.line}}; background: transparent; }"
        "QSpinBox::up-button, QDoubleSpinBox::up-button {"
        " subcontrol-position: top right; border-top-right-radius: 4px; }"
        "QSpinBox::down-button, QDoubleSpinBox::down-button {"
        " subcontrol-position: bottom right; border-bottom-right-radius: 4px; }"
        "QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,"
        " QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover {"
        " background: {{color.canon.nested}}; }"
        "QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {"
        " image: url(\"%1\"); width: 8px; height: 5px; }"
        "QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {"
        " image: url(\"%2\"); width: 8px; height: 5px; }"
        "QSpinBox::up-arrow:disabled, QDoubleSpinBox::up-arrow:disabled,"
        " QSpinBox::down-arrow:disabled, QDoubleSpinBox::down-arrow:disabled,"
        " QSpinBox::up-arrow:off, QDoubleSpinBox::up-arrow:off,"
        " QSpinBox::down-arrow:off, QDoubleSpinBox::down-arrow:off { image: none; }")
        .arg(up, down);
}


RadioSetupDialog::RadioSetupDialog(RadioModel* model, AudioEngine* audio,
                                   TgxlConnection* tgxl, PgxlConnection* pgxl,
                                   AntennaGeniusModel* ag,
                                   AcomConnection* acom,
                                   SpeConnection* spe,
                                   VkampConnection* vkamp,
                                   LpMeterConnection* lpMeter,
                                   Kpa1500Connection* kpa1500,
                                   Kpa500Connection* kpa500,
                                   QWidget* parent,
                                   Kat500Model* kat500, Kxpa100Model* kxpa100,
                                   RfkitConnection* rfkit)
    : CanonWindow(QStringLiteral("Radio Setup"), parent, Kind::Workspace),
      m_model(model), m_audio(audio),
      m_tgxl(tgxl), m_pgxl(pgxl), m_ag(ag),
      m_acom(acom), m_spe(spe), m_vkamp(vkamp), m_lpMeter(lpMeter),
      m_kpa1500(kpa1500), m_kpa500(kpa500), m_kat500(kat500), m_kxpa100(kxpa100), m_rfkit(rfkit)
{
    theme::setContainer(this, QStringLiteral("canon/radioSetup"));
    // Size and position persist under the key it used as a PersistentDialog,
    // so saved geometry carries over; it resizes from every edge. 40 px taller
    // than before for the canon header.
    setGeometryKey(QStringLiteral("RadioSetupDialogGeometry"));
    // The width is fixed: the pages are laid out for it. The height is the
    // operator's, from 720 up.
    setFixedWidth(960);
    setMinimumHeight(720);
    FramelessResizer::install(this);
    bodyWidget()->setObjectName(QStringLiteral("radioSetupBody"));
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kRadioSetupStyle) + canonScrollBarRules() + spinArrowRules() + canonIndicatorRules();
    });

    auto* layout = new QVBoxLayout(bodyWidget());
    layout->setContentsMargins(22, 18, 22, 20);
    layout->setSpacing(10);
    layout->addWidget(makeCanonHeader(QStringLiteral("Radio Setup")));

    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("radioSetupSearch"));
    search->setPlaceholderText(QStringLiteral("Search settings (%1)")
        .arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)));
    search->setClearButtonEnabled(true);
    search->setAccessibleName(QStringLiteral("Search Radio Setup settings"));
    search->setAccessibleDescription(
        QStringLiteral("Type a feature, device, or setting name to filter the navigation list."));
    search->setMinimumHeight(38);
    layout->addWidget(search);

    auto* content = new QSplitter(Qt::Horizontal);
    content->setChildrenCollapsible(false);

    m_navigation = new QTreeWidget;
    m_navigation->setObjectName(QStringLiteral("radioSetupNavigation"));
    m_navigation->setHeaderHidden(true);
    m_navigation->setRootIsDecorated(false);
    m_navigation->setIndentation(14);
    m_navigation->setUniformRowHeights(false);
    m_navigation->setMinimumWidth(235);
    m_navigation->setMaximumWidth(340);
    m_navigation->setItemsExpandable(false);
    m_navigation->setExpandsOnDoubleClick(false);
    new NavigationHeaderClickBlocker(m_navigation);
    m_navigation->setAccessibleName(QStringLiteral("Radio Setup categories"));
    m_navigation->setAccessibleDescription(
        QStringLiteral("Use the arrow keys to move between categories and settings pages."));
    content->addWidget(m_navigation);

    auto* pageHost = new QWidget;
    auto* pageLayout = new QVBoxLayout(pageHost);
    pageLayout->setContentsMargins(16, 4, 4, 4);
    pageLayout->setSpacing(10);
    m_pageTitle = new QLabel;
    m_pageTitle->setAccessibleName(QStringLiteral("Current settings page"));
    setTone(m_pageTitle, Tone::Title);
    pageLayout->addWidget(m_pageTitle);
    m_pages = new QStackedWidget;
    m_pages->setObjectName(QStringLiteral("radioSetupPages"));
    m_pages->setAccessibleName(QStringLiteral("Settings page content"));
    pageLayout->addWidget(m_pages, 1);
    content->addWidget(pageHost);
    content->setStretchFactor(0, 0);
    content->setStretchFactor(1, 1);
    content->setSizes({260, 700});

    auto addCategory = [this](const QString& name) {
        auto* item = new QTreeWidgetItem(m_navigation, {name});
        item->setFlags(Qt::ItemIsEnabled);
        QFont font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        return item;
    };

    auto* radioCategory = addCategory(QStringLiteral("RADIO"));
    auto* signalCategory = addCategory(QStringLiteral("RECEIVE & TRANSMIT"));
    auto* hardwareCategory = addCategory(QStringLiteral("CONTROLLERS & HARDWARE"));
    auto* onlineCategory = addCategory(QStringLiteral("ONLINE & APPEARANCE"));

    auto addPage = [this](QTreeWidgetItem* category, const QString& name,
                         const QString& keywords, std::function<QWidget*()> builder,
                         bool eager = false) {
        QWidget* placeholder = eager ? wrapTabInScrollArea(builder()) : new QWidget;
        const int index = m_pages->addWidget(placeholder);
        auto* item = new QTreeWidgetItem(category, {name});
        item->setData(0, Qt::UserRole, index);
        item->setData(0, Qt::UserRole + 1, keywords);
        item->setToolTip(0, keywords);
        m_pageIndexes.insert(name, index);
        m_pageItems.insert(index, item);
        if (!eager) {
            m_deferredBuilders[index] = std::move(builder);
        }
        return item;
    };

    // Build only the default (Radio) tab eagerly; defer the rest until first
    // selected.  This avoids hardware-probing calls (QSerialPortInfo,
    // QMediaDevices) during construction, which crash on some Wayland/Qt 6.11
    // configurations (#1776).
    QTreeWidgetItem* firstItem = addPage(radioCategory, QStringLiteral("Radio"),
        QStringLiteral("identity nickname callsign firmware license model region remote power"),
        [this] { return buildRadioTab(); }, true);
    addPage(radioCategory, QStringLiteral("Network"),
        QStringLiteral("ip address dhcp static ethernet connection network"),
        [this] { return buildNetworkTab(); });
    addPage(radioCategory, QStringLiteral("GPS"),
        QStringLiteral("gpsdo satellite location oscillator time"), [this] { return buildGpsTab(); });
    m_gpsPageIndex = m_pageIndexes.value(QStringLiteral("GPS"));
    addPage(signalCategory, QStringLiteral("Audio"),
        QStringLiteral("speaker microphone device sample rate latency sound dax"), [this] { return buildAudioTab(); });
    // ANAN-100D port (operator, 31.10): "Transmit" = TX profiles + TX User
    // Out matrix, "Receive" = decoder switches + RX User Out matrix (both
    // rebuilt for this radio). The Flex "Phone & CW" page (duplicates the
    // TX / Mic / CW applets) is not registered.
    addPage(signalCategory, QStringLiteral("Transmit"),
        QStringLiteral("tx transmit profile user out open collector oc band"), [this] { return buildTxTab(); });
    addPage(signalCategory, QStringLiteral("Receive"),
        QStringLiteral("rx receive decoder cw rtty decode user out open collector oc band"), [this] { return buildRxTab(); });
    addPage(signalCategory, QStringLiteral("Filters"),
        QStringLiteral("filter bandwidth low high cut mode"), [this] { return buildFiltersTab(); });
    m_filtersPageIndex = m_pageIndexes.value(QStringLiteral("Filters"));
    // Calibration page (HL2 and any future family that cannot calibrate itself).
    // Gated on the CAPABILITY, not on the family name: "does this radio correct
    // its own oscillator" is the question, and a Flex answers it on the Receive
    // page with its own hardware calibration.
    QTreeWidgetItem* calItem = addPage(radioCategory, QStringLiteral("Calibration"),
        QStringLiteral("frequency calibration ppb ppm oscillator crystal clock error wwv gpsdo zero beat"),
        [this] { return buildCalibrationTab(); });
    m_calibrationPageIndex = m_pageIndexes.value(QStringLiteral("Calibration"));
    setNavigationItemHidden(calItem, !m_model->backendCapabilities().hostFrequencyCalibration);
    connect(m_model, &RadioModel::connectionStateChanged, this, [this, calItem] {
        settleNavigationLayout(m_navigation, setNavigationItemHidden(
            calItem, !m_model->backendCapabilities().hostFrequencyCalibration));
        // A different radio may now be connected — re-read its own calibration
        // so a later Trim press cannot commit the previous radio's number.
        if (m_calibrationReseed)
            m_calibrationReseed();
    });
    // ANAN-100D port: codec volume is in the title bar (PC Audio / Codec) and
    // the microphone choice in the Mic/CW applet; buildAnanAudioTab() is unused.
    // ANAN Hardware page (ADC dither / random). Gated on the backend
    // declaring the hw.get/hw.set extension (capabilities().extensionNamespaces),
    // not a family string (#5554), like the Calibration page.
    QTreeWidgetItem* hwItem = addPage(radioCategory, QStringLiteral("ANAN Hardware"),
        QStringLiteral("anan adc dither random ltc2208 spur"),
        [this] { return buildHl2HardwareTab(); });
    m_hl2HardwarePageIndex = m_pageIndexes.value(QStringLiteral("ANAN Hardware"));
    m_hl2HardwareItem = hwItem;
    setNavigationItemHidden(hwItem, !declaresHl2Extension());
    // Build 1095 (operator, 17.12: "ANAN Hardware turns into Odyssey only when
    // clicked, and goes back once the window is closed"): the page is named
    // after the connected radio's model from the start, not only once the
    // page has been built (its hw.get reply renamed it until now).
    const auto nameHardwarePage = [this, hwItem]() {
        const QString model = m_model->isConnected() && declaresHl2Extension()
            ? m_model->backendCapabilities().model : QString();
        if (!model.isEmpty())
            hwItem->setText(0, model);
    };
    nameHardwarePage();
    connect(m_model, &RadioModel::connectionStateChanged, this, [this, hwItem, nameHardwarePage] {
        settleNavigationLayout(m_navigation,
                               setNavigationItemHidden(hwItem, !declaresHl2Extension()));
        nameHardwarePage();   // build 1095
        // A different radio may now be connected — re-read ITS options, or the
        // next click would write the previous radio's settings into this one.
        if (m_hl2HardwareReseed)
            m_hl2HardwareReseed();
    });
    // Droop Correction page — mirrors the Calibration page immediately above:
    // gated on the CAPABILITY (RadioCapabilities::hostDroopCalibration, the
    // ANAN-G2 today), with the ANAN namespace enforced at the request boundary.
    QTreeWidgetItem* droopItem = addPage(radioCategory, QStringLiteral("Droop Correction"),
        QStringLiteral("droop calibration ddc0 panadapter spectrum sweep decimation edge cic"),
        [this] { return buildDroopCalibrationTab(); });
    m_droopCalibrationPageIndex = m_pageIndexes.value(QStringLiteral("Droop Correction"));
    setNavigationItemHidden(droopItem, !droopCalibrationAvailable(m_model->backend()));
    connect(m_model, &RadioModel::connectionStateChanged, this, [this, droopItem] {
        settleNavigationLayout(m_navigation, setNavigationItemHidden(
            droopItem, !droopCalibrationAvailable(m_model->backend())));
        if (m_droopReseed)
            m_droopReseed();
    });
    addPage(hardwareCategory, QStringLiteral("Antennas"),
        QStringLiteral("antenna names ant1 ant2 rx in transverter"), [this] { return buildAntennaNamesTab(); });
    addPage(hardwareCategory, QStringLiteral("Transverters"),
        QStringLiteral("xvtr transverter if frequency offset power"), [this] { return buildXvtrTab(); });
    // External APD tab (#2186) — only present on radios that report
    // `apd configurable=1` (FLEX-8x00 series with SmartSDR 4.2.18+).
    QTreeWidgetItem* apdItem = addPage(hardwareCategory, QStringLiteral("APD"),
        QStringLiteral("adaptive predistortion amplifier sampler linearization"), [this] { return buildApdTab(); });
    m_apdPageIndex = m_pageIndexes.value(QStringLiteral("APD"));
    setNavigationItemHidden(apdItem, !m_model->transmitModel().apdConfigurable());
    connect(&m_model->transmitModel(), &TransmitModel::apdStateChanged,
            this, [this, apdItem] {
        settleNavigationLayout(m_navigation, setNavigationItemHidden(
            apdItem, !m_model->transmitModel().apdConfigurable()));
    });
    // ANAN-100D port (operator, 31.10): Flex "USB Cables" page not registered.
    addPage(hardwareCategory, QStringLiteral("Peripherals"),
        QStringLiteral("controllers amplifier tuner antenna genius pgxl tgxl manual ip"), [this] { return buildPeripheralsTab(); });
    addPage(onlineCategory, QStringLiteral("Appearance & Behavior"),
        QStringLiteral("themes colors display font vision contrast click wheel ui enhancements"), [this] { return buildUiEnhancementsTab(); });
    addPage(onlineCategory, QStringLiteral("SmartLink"),
        QStringLiteral("remote internet certificate security pin wan"), [this] { return buildSmartLinkTab(); });
    m_smartLinkPageIndex = m_pageIndexes.value(QStringLiteral("SmartLink"));
    addPage(onlineCategory, QStringLiteral("QRZ & Callsigns"),
        QStringLiteral("qrz callsign lookup spots contact online account"), [this] { return buildQrzTab(); });
#ifdef HAVE_SERIALPORT
    addPage(hardwareCategory, QStringLiteral("Serial & Controllers"),
        QStringLiteral("serial flexcontrol midi controller knob com port baud ptt cw"), [this] { return buildSerialTab(); });
#endif

    m_navigation->expandAll();
    connect(m_navigation, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem* current, QTreeWidgetItem* previous) {
        if (!current) {
            return;
        }
        if (!isCapabilityPageAvailable(current)) {
            selectTab(QStringLiteral("Radio"));
            return;
        }
        if (!current->parent()) {
            QTreeWidgetItem* next = previous && m_navigation->itemAbove(current) == previous
                ? m_navigation->itemBelow(current)
                : m_navigation->itemAbove(current);
            // Arrowing up onto the topmost "RADIO" header has nothing above it,
            // so itemAbove() is null and the highlight would rest on the header.
            // Clamp to the first child page below instead (#4183).
            if (!next || !next->parent()) {
                next = m_navigation->itemBelow(current);
            }
            if (next && next->parent()) {
                m_navigation->setCurrentItem(next);
            }
            return;
        }
        const int index = current->data(0, Qt::UserRole).toInt();
        buildDeferredTab(index);
        m_pages->setCurrentIndex(index);
        m_pageTitle->setText(current->text(0));
        // Build 524: once the page is laid out.
        QTimer::singleShot(0, this, [this] { fitWidthToCurrentPage(); });
    });
    connect(search, &QLineEdit::textChanged, this, [this](const QString& text) {
        const QString needle = text.trimmed();
        QTreeWidgetItem* firstVisible = nullptr;
        bool navigationChanged = false;
        for (int i = 0; i < m_navigation->topLevelItemCount(); ++i) {
            QTreeWidgetItem* category = m_navigation->topLevelItem(i);
            bool anyVisible = false;
            for (int j = 0; j < category->childCount(); ++j) {
                QTreeWidgetItem* item = category->child(j);
                const QString haystack = item->text(0) + QStringLiteral(" ")
                    + item->data(0, Qt::UserRole + 1).toString();
                const bool matches = needle.isEmpty()
                    || haystack.contains(needle, Qt::CaseInsensitive);
                // Capability-gated rows must survive the filter: recomputing
                // setHidden() purely from the keyword match would unhide a page
                // the radio cannot use (typing "calibration" on a Flex would
                // surface the HL2-only page, whose controls move while nothing
                // reaches the radio).
                const bool apdRow = item == m_pageItems.value(m_apdPageIndex);
                const bool calRow = item == m_pageItems.value(m_calibrationPageIndex);
                const bool droopRow = item == m_pageItems.value(m_droopCalibrationPageIndex);
                const bool hl2HwRow = item == m_pageItems.value(m_hl2HardwarePageIndex);
                const bool gated =
                    (isFlexOnlyPage(item) && !isCapabilityPageAvailable(item))
                    || (isGpsPage(item)
                        && !isGpsSetupAvailable())
                    || (apdRow && !m_model->transmitModel().apdConfigurable())
                    || (calRow && !m_model->backendCapabilities().hostFrequencyCalibration)
                    || (droopRow && !droopCalibrationAvailable(m_model->backend()))
                    || (hl2HwRow && !declaresHl2Extension());
                if (!gated) {
                    navigationChanged |= setNavigationItemHidden(item, !matches);
                }
                anyVisible = anyVisible || !item->isHidden();
                if (!item->isHidden() && !firstVisible) {
                    firstVisible = item;
                }
            }
            navigationChanged |= setNavigationItemHidden(category, !anyVisible);
            category->setExpanded(true);
        }
        settleNavigationLayout(m_navigation, navigationChanged);
        // Stash the first match but do NOT make it current here: selecting it
        // fires currentItemChanged → buildDeferredTab, which would eagerly
        // construct and hardware-probe deferred pages (Audio, Serial,
        // Peripherals) on every keystroke — the probe-on-navigate deferral
        // #1776 exists to avoid. Enter commits the highlight instead (#4183).
        // With an empty needle every page "matches", so leave the stash null —
        // Enter with no query typed is then a no-op rather than jumping to (and
        // building) the first page.
        m_searchFirstMatch = needle.isEmpty() ? nullptr : firstVisible;
    });
    connect(search, &QLineEdit::returnPressed, this, [this] {
        if (m_searchFirstMatch && !m_searchFirstMatch->isHidden()) {
            m_navigation->setCurrentItem(m_searchFirstMatch);
        }
    });
    auto* findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(findAction, &QAction::triggered, search, [search] {
        search->setFocus();
        search->selectAll();
    });
    addAction(findAction);
    m_navigation->setCurrentItem(firstItem);
    connect(m_model, &RadioModel::capabilitiesChanged, this,
            [this](bool, const RadioCapabilities&) {
        updateRadioCapabilityVisibility();
    });
    connect(m_model, &RadioModel::connectionStateChanged, this,
            [this](bool) {
        updateRadioCapabilityVisibility();
    });
    connect(m_model, &RadioModel::oscillatorChanged, this,
            [this] {
        updateRadioCapabilityVisibility();
    });
    connect(m_model, &RadioModel::gpsStatusChanged, this,
            [this] {
        updateRadioCapabilityVisibility();
    });
    updateRadioCapabilityVisibility();
    layout->addWidget(content, 1);
}

void RadioSetupDialog::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    // This dialog is persistent and may have been hidden while the selected
    // radio or an optional Flex GPSDO changed. Re-evaluate every gated page and
    // group before presenting the cached widget tree again.
    updateRadioCapabilityVisibility();
    // The dialog is a showOrRaisePersistent singleton and pages are built once,
    // so anything that changed the stored calibration while it was closed (a
    // `freqcal` bridge call, a different radio) has to be re-read here.
    if (m_calibrationReseed)
        m_calibrationReseed();
    if (m_droopReseed)
        m_droopReseed();
    if (m_hl2HardwareReseed)
        m_hl2HardwareReseed();
    // Same reason, for the PC audio device lists: a headset connected or
    // removed while this dialog was hidden has to be picked up on show.
    if (m_audioDeviceReseed)
        m_audioDeviceReseed();
    // Same reasoning, for every serial-port combo on a page that has been
    // built: the platform's port list can have changed completely while the
    // dialog was hidden, and there is no hotplug signal to tell us.
    for (const auto& reseed : m_serialPortReseeds)
        reseed();
}

bool RadioSetupDialog::declaresHl2Extension() const
{
    // Ask what the backend declares (it answers hw.get / hw.set), the same check
    // the page's reseed makes. No backend → page hidden, matching the
    // Calibration and Droop pages.
    return m_model && m_model->backendDeclaresExtension(QStringLiteral("hl2"));
}

bool RadioSetupDialog::isFlexOnlyPage(const QTreeWidgetItem* item) const
{
    if (!item) {
        return false;
    }
    const int index = item->data(0, Qt::UserRole).toInt();
    return index == m_filtersPageIndex || index == m_smartLinkPageIndex;
}

bool RadioSetupDialog::isCapabilityPageAvailable(const QTreeWidgetItem* item) const
{
    if (!m_model || !item) {
        return false;
    }
    const int index = item->data(0, Qt::UserRole).toInt();
    if (index == m_droopCalibrationPageIndex) {
        return droopCalibrationAvailable(m_model->backend());
    }
    if (!m_model->isConnected()) {
        return true;
    }
    const RadioCapabilities caps = m_model->backendCapabilities();
    if (index == m_filtersPageIndex) {
        return caps.hasSharpFilters;
    }
    if (index == m_smartLinkPageIndex) {
        return caps.hasSmartLink;
    }
    return true;
}

bool RadioSetupDialog::isGpsSetupAvailable() const
{
    // ANAN fork build 1092 (operator, 17.12: "the GPS menu can go entirely,
    // there is nothing to control"): only a connected radio with GPS
    // hardware (a Flex with the GPSDO option) shows the page; with nothing
    // connected the presumed radio is an openHPSDR one, which has none.
    if (!m_model)
        return false;
    if (m_model->isConnected())
        return m_model->hasGpsSetupHardware();
    return m_model->uiCapabilities().family == QLatin1String("flex");
}

bool RadioSetupDialog::isGpsPage(const QTreeWidgetItem* item) const
{
    return item && item->data(0, Qt::UserRole).toInt() == m_gpsPageIndex;
}

void RadioSetupDialog::updateRadioCapabilityVisibility()
{
    // ANAN fork build 302: while nothing is connected the fields follow what
    // an openHPSDR radio declares (RadioModel::uiCapabilities), so no Flex
    // field is offered before the radio connects; `live` keeps the session key.
    const bool live = m_model->isConnected();
    const bool connected = true;
    const RadioCapabilities caps = m_model->uiCapabilities();
    // M3b: these legacy info-field hides await their scoped migration.
    // This legacy radio/API status is distinct from the host knob settings.
    if (m_flexControlInfoField) {
        m_flexControlInfoField->setVisible(!connected || caps.hasFlexControlIntegration);
    }
    if (m_multiFlexInfoField) {
        m_multiFlexInfoField->setVisible(!connected || caps.hasMultiClientSessions);
    }
    // ANAN fork build 1091: hidden, not dimmed -- a greyed "Remote On" /
    // "Reboot" read as something this radio has.
    if (m_remoteOnInfoField) {
        m_remoteOnInfoField->setVisible(caps.hasRemoteOnControl);
    }
    if (m_rebootInfoField) {
        m_rebootInfoField->setVisible(caps.canReboot);
    }
    if (m_licenseInfoGroup) {
        applyCapabilityClusterVisibility(m_licenseInfoGroup, connected, caps.hasLicenseInfo);
    }
    if (m_networkIdentityGroup) {
        applyCapabilityClusterVisibility(
            m_networkIdentityGroup, connected, caps.hasNetworkConfigurationReadback);
    }
    if (m_vitaReceiveBufferLabel) {
        applyCapabilitySurfaceAvailability(
            m_vitaReceiveBufferLabel, connected, caps.usesVita49Transport,
            tr("Not supported by this radio"));
    }
    if (m_vitaReceiveBufferControls) {
        applyCapabilitySurfaceAvailability(
            m_vitaReceiveBufferControls, connected, caps.usesVita49Transport,
            tr("Not supported by this radio"));
    }
    if (m_vitaReceiveBufferStatus) {
        applyCapabilitySurfaceAvailability(
            m_vitaReceiveBufferStatus, connected, caps.usesVita49Transport,
            tr("Not supported by this radio"));
    }
    if (m_networkMtuLabel) {
        applyCapabilitySurfaceAvailability(
            m_networkMtuLabel, connected, caps.usesVita49Transport,
            tr("Not supported by this radio"));
    }
    if (m_networkMtuControl) {
        applyCapabilitySurfaceAvailability(
            m_networkMtuControl, connected, caps.usesVita49Transport,
            tr("Not supported by this radio"));
    }
    if (m_privateIpPolicyLabel) {
        applyCapabilitySurfaceAvailability(
            m_privateIpPolicyLabel, connected, caps.hasPrivateIpConnectionPolicy,
            tr("Not supported by this radio"));
    }
    if (m_privateIpPolicyControl) {
        applyCapabilitySurfaceAvailability(
            m_privateIpPolicyControl, connected, caps.hasPrivateIpConnectionPolicy,
            tr("Not supported by this radio"));
    }
    if (m_ipDhcpButton) {
        const bool canConfigure = caps.hasClientNetworkConfig;
        const QString sessionKey = live
            ? QStringLiteral("%1:%2").arg(m_model->family(), m_model->serial())
            : QString();
        const QString tip = canConfigure
            ? QString()
            : tr("Changing the radio's IP configuration is not supported by this radio.");
        const bool isStatic = m_model->hasStaticIp();
        applyIpConfigPresentation(
            m_ipConfigPresentation, sessionKey, canConfigure, isStatic,
            isStatic ? m_model->staticIp() : m_model->ip(),
            isStatic ? m_model->staticNetmask() : m_model->netmask(),
            isStatic ? m_model->staticGateway() : m_model->gateway(),
            m_ipDhcpButton, m_ipStaticButton, m_staticIpEdit,
            m_staticMaskEdit, m_staticGatewayEdit, m_ipApplyButton, tip);
        if (m_validateIpConfig) { m_validateIpConfig(false); }
    }
    if (m_audioCompressionGroup) {
        m_audioCompressionGroup->setVisible(!connected || caps.hasAudioCompression);
    }
    // The host serial knob settings remain available for every radio (#5778).
    // Only the legacy radio/API info field above follows radio capabilities.
    if (m_optionsLabel) {
        m_optionsLabel->setText(radioOptionsText(m_model));
    }

    const QLineEdit* search = findChild<QLineEdit*>(QStringLiteral("radioSetupSearch"));
    const QString needle = search ? search->text().trimmed() : QString();
    bool navigationChanged = false;
    for (const int index : {m_filtersPageIndex, m_smartLinkPageIndex}) {
        if (QTreeWidgetItem* item = m_pageItems.value(index, nullptr)) {
            const QString haystack = item->text(0) + QStringLiteral(" ")
                + item->data(0, Qt::UserRole + 1).toString();
            navigationChanged |= setNavigationItemHidden(item, !isCapabilityPageAvailable(item)
                            || (!needle.isEmpty()
                                && !haystack.contains(needle, Qt::CaseInsensitive)));
        }
    }

    if (QTreeWidgetItem* gpsItem = m_pageItems.value(m_gpsPageIndex, nullptr)) {
        const QString haystack = gpsItem->text(0) + QStringLiteral(" ")
            + gpsItem->data(0, Qt::UserRole + 1).toString();
        navigationChanged |= setNavigationItemHidden(gpsItem, !isGpsSetupAvailable()
                           || (!needle.isEmpty()
                               && !haystack.contains(needle, Qt::CaseInsensitive)));
    }
    settleNavigationLayout(m_navigation, navigationChanged);

    const bool currentPageUnavailable = m_navigation
        && (!isCapabilityPageAvailable(m_navigation->currentItem())
            || (!isGpsSetupAvailable()
                && isGpsPage(m_navigation->currentItem())));
    if (currentPageUnavailable) {
        if (QLineEdit* mutableSearch = findChild<QLineEdit*>(
                QStringLiteral("radioSetupSearch"))) {
            mutableSearch->clear();
        }
        selectTab(QStringLiteral("Radio"));
    }
}

void RadioSetupDialog::done(int result)
{
    // QDialog routes Escape, reject() and accept() through done(), bypassing
    // closeEvent. Keep those paths behind the same guard without redirecting
    // reject() to close() (which recurses during Qt's close path).
    if (!m_peripheralRemovalPending) {
        // Escape is a close like the corner button: it keeps the
        // uncommitted Peripherals edits too.
        for (const auto& saver : m_peripheralRowSavers)
            saver();
        CanonWindow::done(result);
    }
}

void RadioSetupDialog::closeEvent(QCloseEvent* event)
{
    if (m_peripheralRemovalPending) {
        event->ignore();
        return;
    }
    // Persist any uncommitted "user cleared IP" edits in the Peripherals
    // tab before the base class flushes geometry to AppSettings.
    for (const auto& saver : m_peripheralRowSavers)
        saver();
    CanonWindow::closeEvent(event);
}

// ── Radio tab ─────────────────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildRadioTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Toggle button style: green when on, red when off

    auto makeToggle = [](bool checked) {
        auto* btn = new QPushButton(checked ? "Enabled" : "Disabled");
        btn->setCheckable(true);
        btn->setChecked(checked);
        return btn;
    };

    // Radio Information group
    {
        auto* group = new QGroupBox("Radio Information");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        grid->setColumnStretch(0, 1);
        grid->setColumnStretch(1, 1);

        m_serialLabel = makeValueLabel(radioSerialNumber(m_model));
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Radio Serial Number"),
                                              QStringLiteral("Serial:"),
                                              m_serialLabel),
                        0, 0);

        // displayOrDash, never a default: m_region is set only by Flex paths
        // (`info` reply, RadioDelta), so it is always empty on an HL2 and must
        // show the em-dash like every other empty value here (#5507).
        m_regionLabel = makeValueLabel(displayOrDash(m_model->region()));
        // A copyable status field like Serial:/HW Version: (selectable, with a
        // CopyValueButton), not a toggle-styled box, which read as pressable
        // (#5507).
        // ANAN fork build 1091 (operator, 17.12: "check the radio menu for
        // Flex leftovers that mislead"): Region and Options are Flex radio
        // facts (always "--" on an openHPSDR radio), shown for Flex only.
        const bool flexRadio = m_model->uiCapabilities().family == QLatin1String("flex");
        QWidget* regionField = makeCopyableInfoField(QStringLiteral("Region"),
                                                     QStringLiteral("Region:"),
                                                     m_regionLabel, kInfoRightLabelWidth);
        regionField->setVisible(flexRadio);
        grid->addWidget(regionField, 0, 1);

        m_hwVersionLabel = makeValueLabel(prefixedVersion(m_model->version()));
        grid->addWidget(makeCopyableInfoField(QStringLiteral("HW Version"),
                                              QStringLiteral("HW Version:"),
                                              m_hwVersionLabel),
                        1, 0);

        m_remoteOnBtn = makeToggle(m_model->remoteOnEnabled());
        connect(m_remoteOnBtn, &QPushButton::toggled, this, [this](bool on) {
            m_remoteOnBtn->setText(on ? "Enabled" : "Disabled");
            m_model->setRemoteOnEnabled(on);
        });
        m_remoteOnInfoField = makeInfoField(QStringLiteral("Remote On:"), m_remoteOnBtn,
                                            kInfoRightLabelWidth);
        grid->addWidget(m_remoteOnInfoField, 1, 1);

        m_optionsLabel = makeValueLabel(radioOptionsText(m_model));
        QWidget* optionsField = makeCopyableInfoField(QStringLiteral("Options"),
                                                      QStringLiteral("Options:"),
                                                      m_optionsLabel);
        optionsField->setVisible(flexRadio);   // build 1091
        grid->addWidget(optionsField, 2, 0);

        // FlexControl support is a status, not a setting: it shows whether
        // AetherSDR currently holds control via the FlexRadio API, tracking
        // isConnected() live like rebootBtn above.
        auto* fcLbl = new QLabel;
        auto updateFcLbl = [fcLbl](bool connected) {
            fcLbl->setText(connected ? "Enabled" : "Disabled");
            setChip(fcLbl, connected ? Chip::On : Chip::Off);
        };
        updateFcLbl(m_model->isConnected());
        fcLbl->setAlignment(Qt::AlignCenter);
        connect(m_model, &RadioModel::connectionStateChanged, this, updateFcLbl);
        m_flexControlInfoField = makeInfoField(QStringLiteral("FlexControl:"), fcLbl,
                                               kInfoRightLabelWidth);
        grid->addWidget(m_flexControlInfoField, 2, 1);

        auto* mfBtn = makeToggle(m_model->multiFlexEnabled());
        connect(mfBtn, &QPushButton::toggled, this, [this, mfBtn](bool on) {
            mfBtn->setText(on ? "Enabled" : "Disabled");
            m_model->setMultiFlexEnabled(on);
        });
        m_multiFlexInfoField = makeInfoField(QStringLiteral("multiFLEX:"), mfBtn,
                                             kInfoRightLabelWidth);
        grid->addWidget(m_multiFlexInfoField, 3, 1);

        auto* rebootBtn = new QPushButton(QStringLiteral("Reboot Radio"));
        setButtonRole(rebootBtn, ButtonRole::Danger);
        // Only enable when actually connected; subscribe so disconnect/reconnect
        // disables/re-enables the button without the user having to reopen the
        // dialog. rebootRadio() also early-returns on disconnected, but the
        // disabled state makes the affordance discoverable rather than silent.
        // F3 (#4448): also gate on the backend supporting a client reboot — HL2
        // is RX-only with no reboot command, and offering it would send a
        // meaningless command and trigger a forced disconnect.
        rebootBtn->setEnabled(m_model->isConnected() && m_model->backendCapabilities().canReboot);
        connect(m_model, &RadioModel::connectionStateChanged, rebootBtn,
                [this, rebootBtn](bool connected) {
            rebootBtn->setEnabled(connected && m_model->backendCapabilities().canReboot);
        });
        connect(rebootBtn, &QPushButton::clicked, this, [this] {
            const bool wan = m_model->isWan();
            const QString body = wan
                ? QStringLiteral("Reboot the connected radio now?\n\n"
                                 "AetherSDR will disconnect. SmartLink/WAN sessions "
                                 "do not auto-reconnect today — you will need to "
                                 "reconnect manually once the radio finishes booting.")
                : QStringLiteral("Reboot the connected radio now?\n\n"
                                 "AetherSDR will disconnect and automatically reconnect "
                                 "once the radio finishes booting.");
            const QPointer<RadioSetupDialog> self(this);
            const QPointer<RadioModel> model(m_model);
            ScopedChildWidget<QMessageBox> boxOwner(
                QMessageBox::Warning, QStringLiteral("Reboot Radio"), body,
                QMessageBox::Ok | QMessageBox::Cancel, this);
            boxOwner.get()->setDefaultButton(QMessageBox::Cancel);
            const int ret = boxOwner.get()->exec();
            if (!self || !boxOwner || !model || self->m_model != model.data()
                || ret != QMessageBox::Ok) {
                return;
            }
            model->rebootRadio();
            self->close();
        });
        m_rebootInfoField = makeInfoField(QStringLiteral("Reboot:"), rebootBtn,
                                          kInfoLeftLabelWidth);
        grid->addWidget(m_rebootInfoField, 3, 0);

        // The radio's firmware, as it reports it. Updating it lives in the
        // Updates window (File → Update...).
        auto* fwVersion = makeValueLabel(displayOrDash(m_model->softwareVersion()));
        grid->addWidget(makeCopyableInfoField(QStringLiteral("FW Version"),
                                              QStringLiteral("FW Version:"), fwVersion),
                        4, 0);
        connect(m_model, &RadioModel::infoChanged, fwVersion, [this, fwVersion] {
            fwVersion->setText(displayOrDash(m_model->softwareVersion()));
        });

        connect(m_model, &RadioModel::infoChanged, this, [this] {
            if (m_serialLabel) {
                m_serialLabel->setText(radioSerialNumber(m_model));
            }
            if (m_hwVersionLabel) {
                m_hwVersionLabel->setText(prefixedVersion(m_model->version()));
            }
            // Region: was missing from this lambda — m_regionLabel had no
            // setText anywhere in the file, so it froze at construction while
            // its three neighbours here refreshed. RadioModel::disconnectFromRadio
            // clears m_region, so even on a Flex the label went on showing the
            // PREVIOUS radio's region after a disconnect. (#5507 item 3)
            if (m_regionLabel) {
                m_regionLabel->setText(displayOrDash(m_model->region()));
            }
            if (m_optionsLabel) {
                m_optionsLabel->setText(radioOptionsText(m_model));
            }
        });

        for (auto* lbl : group->findChildren<QLabel*>()) {
            if (!hasTone(lbl))
                applyLabelStyle(lbl);
        }

        vbox->addWidget(group);
    }

    // Radio Identification group
    {
        auto* group = new QGroupBox("Radio Identification");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        grid->setColumnStretch(0, 1);
        grid->setColumnStretch(1, 1);

        m_modelLabel = makeValueLabel(displayOrDash(m_model->model()));
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Model"),
                                              QStringLiteral("Model:"),
                                              m_modelLabel),
                        0, 0);

        // Radio-owned nicknames may be empty. Other radios use the local store.
        QString initialNickname = m_model->nickname();
        {
            const RadioInfo info = m_model->lastRadioInfo();
            if (!anan::AnanDiscovery::nicknameLivesOnRadio(info))
                initialNickname = anan::AnanDiscovery::effectiveNickname(
                    info.family, info.serial,
                    info.model.isEmpty() ? m_model->name() : info.model);
        }
        m_nicknameEdit = new QLineEdit(initialNickname);
        grid->addWidget(makeInfoField(QStringLiteral("Nickname:"), m_nicknameEdit,
                                      kInfoRightLabelWidth),
                        0, 1);

        m_callsignEdit = new QLineEdit(m_model->callsign());
        // Named for the screen reader and for the automation bridge, which
        // resolves controls by objectName / class / accessibleName. Both of
        // these fields were anonymous QLineEdits among many, so neither could
        // be driven in a test nor announced to a screen reader.
        m_callsignEdit->setAccessibleName(tr("Station callsign"));
        m_callsignEdit->setAccessibleDescription(
            tr("Your callsign, used for PSK Reporter, WSPR and spotting"));
        m_nicknameEdit->setAccessibleName(tr("Radio nickname"));
        m_nicknameEdit->setObjectName(QStringLiteral("radioNicknameEdit"));
        m_nicknameEdit->setProperty("aetherAutomationEditCommit", true);
        // Read from the start, not scrolled to the cursor at the end.
        m_nicknameEdit->setCursorPosition(0);
        m_callsignEdit->setCursorPosition(0);
        grid->addWidget(makeInfoField(QStringLiteral("Callsign:"), m_callsignEdit),
                        1, 0);

        connect(m_nicknameEdit, &QLineEdit::editingFinished, this, [this] {
            // Return on an untouched field must not write radio-persisted identity.
            if (!m_nicknameEdit->isModified()) {
                return;
            }
            const QString entered = m_nicknameEdit->text();
            m_nicknameEdit->setModified(false);
            const RadioInfo info = m_model->lastRadioInfo();
            // Only FlexRadio has an on-radio name store ("radio name" command).
            // Every other family (HL2, the sim demo, any future non-Flex backend)
            // has no wire to store a name, so the "radio name" command is a silent
            // no-op there. For those, persist the operator's nickname client-side,
            // keyed by the radio's stable serial, so discovery shows it in the
            // picker on the next sweep and RadioSetup reads it back on reopen.
            if (anan::AnanDiscovery::nicknameLivesOnRadio(info)) {
                m_nicknamePending = true;
                const quint64 generation = ++m_nicknameEditGeneration;
                const QPointer<RadioSetupDialog> self(this);
                if (m_model->requestRadioNickname(entered, [self, generation](bool) {
                    if (!self || generation != self->m_nicknameEditGeneration) {
                        return;
                    }
                    self->m_nicknamePending = false;
                    if (!self->m_nicknameEdit->isModified()) {
                        self->m_nicknameEdit->setText(self->m_model->nickname());
                    }
                })
                    == ReceiveDispatch::Unsupported) {
                    m_nicknamePending = false;
                    m_nicknameEdit->setText(m_model->nickname());
                }
            } else {
                // Commits eagerly inside; don't rely on the shutdown save.
                anan::AnanDiscovery::setNickname(info.family, info.serial,
                                               entered);
            }
        });
        connect(m_callsignEdit, &QLineEdit::editingFinished, this, [this] {
            // The typed route sends any radio copy before persisting client
            // identity; callsignChanged listeners must not restart on old state.
            const QString entered = m_callsignEdit->text().trimmed().toUpper();
            const RadioSetupRequest request{SetupField::Callsign, entered};
            // Blank or symbol-only edits never erase a station identity.
            if (!request.valid()) {
                m_callsignEdit->setText(m_model->callsign());
                return;
            }
            m_model->requestRadioSetup(request);
            m_callsignEdit->setText(entered);
        });

        connect(m_model, &RadioModel::infoChanged, this, [this] {
            if (m_modelLabel) {
                m_modelLabel->setText(displayOrDash(m_model->model()));
            }
            if (m_nicknameEdit && !m_nicknamePending && !m_nicknameEdit->isModified()
                && anan::AnanDiscovery::nicknameLivesOnRadio(m_model->lastRadioInfo())) {
                m_nicknameEdit->setText(m_model->nickname());
            }
        });
        connect(m_model, &RadioModel::connectionStateChanged, this, [this](bool connected) {
            if (!connected) {
                // SmartLink discards pending replies when its session ends.
                m_nicknamePending = false;
                ++m_nicknameEditGeneration;
                if (m_nicknameEdit && !m_nicknameEdit->isModified()
                    && anan::AnanDiscovery::nicknameLivesOnRadio(m_model->lastRadioInfo())) {
                    m_nicknameEdit->setText(m_model->nickname());
                }
            }
        });

        QString stationVal = AppSettings::instance().value("StationName", "").toString();
        auto* stationEdit = new QLineEdit(
            stationVal.isEmpty() ? QSysInfo::machineHostName() : stationVal);
        stationEdit->setCursorPosition(0);
        stationEdit->setToolTip("Identifies this client to other Multi-Flex stations.\n"
                                "Defaults to OS hostname if empty.");
        // Build 1091: Multi-Flex only (the other stations of one Flex radio).
        QWidget* stationField = makeInfoField(QStringLiteral("Station Name:"), stationEdit,
                                              kInfoRightLabelWidth);
        stationField->setVisible(m_model->uiCapabilities().hasMultiClientSessions);
        grid->addWidget(stationField, 1, 1);
        connect(stationEdit, &QLineEdit::editingFinished, this, [this, stationEdit] {
            m_model->requestRadioSetup({SetupField::ClientStation, stationEdit->text()});
        });

        for (auto* lbl : group->findChildren<QLabel*>()) {
            if (!hasTone(lbl))
                applyLabelStyle(lbl);
        }

        vbox->addWidget(group);
    }

    // License Info group (matches SmartSDR Radio Setup → License Info section)
    {
        auto* group = new QGroupBox("License Info");
        m_licenseInfoGroup = group;
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        grid->setColumnStretch(0, 1);
        grid->setColumnStretch(1, 1);

        // Row 0: Subscription | Expiration
        m_licSubscriptionLabel = makeValueLabel(
            m_model->licenseSubscription().isEmpty() ? "—" : m_model->licenseSubscription());
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Subscription"),
                                              QStringLiteral("Subscription:"),
                                              m_licSubscriptionLabel),
                        0, 0);

        m_licExpirationLabel = makeValueLabel(
            m_model->licenseExpirationDate().isEmpty() ? "—" : m_model->licenseExpirationDate());
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Expiration"),
                                              QStringLiteral("Expiration:"),
                                              m_licExpirationLabel,
                                              kInfoRightLabelWidth),
                        0, 1);

        // Row 1: Radio ID | Licensed version
        m_licRadioIdLabel = makeValueLabel(
            m_model->licenseRadioId().isEmpty() ? "—" : m_model->licenseRadioId());
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Radio ID"),
                                              QStringLiteral("Radio ID:"),
                                              m_licRadioIdLabel),
                        1, 0);

        m_licMaxVersionLabel = makeValueLabel(
            m_model->licenseMaxVersion().isEmpty() ? "—" : m_model->licenseMaxVersion());
        grid->addWidget(makeCopyableInfoField(QStringLiteral("Licensed version"),
                                              QStringLiteral("Licensed version:"),
                                              m_licMaxVersionLabel,
                                              kInfoRightLabelWidth),
                        1, 1);

        for (auto* lbl : group->findChildren<QLabel*>()) {
            if (!hasTone(lbl))
                applyLabelStyle(lbl);
        }

        // Update labels live if license status arrives after dialog opens
        connect(m_model, &RadioModel::infoChanged, this, [this] {
            if (!m_model->licenseSubscription().isEmpty())
                m_licSubscriptionLabel->setText(m_model->licenseSubscription());
            if (!m_model->licenseExpirationDate().isEmpty())
                m_licExpirationLabel->setText(m_model->licenseExpirationDate());
            if (!m_model->licenseRadioId().isEmpty())
                m_licRadioIdLabel->setText(m_model->licenseRadioId());
            if (!m_model->licenseMaxVersion().isEmpty())
                m_licMaxVersionLabel->setText(m_model->licenseMaxVersion());
        });

        vbox->addWidget(group);
    }

    vbox->addStretch(1);
    return page;
}


void RadioSetupDialog::setRadioTabSource(RadioTabBar* bar)
{
    m_radioTabSource = bar;
    if (bar)
        connect(bar, &QObject::destroyed, this, [this]() { m_radioTabSource = nullptr; });
}

// ANAN fork build 1093 (operator, 17.12: "Network should show the current
// connection to the device, and let one search for and choose another
// device, or type its IP -- I think this was here once and went away").
// For an openHPSDR radio (no Flex network read-back): the connected radio,
// the radios discovery finds (the title bar's list) with Start / Stop, a new
// search, and the addresses asked directly (build 1079, the "+" popover).
QWidget* RadioSetupDialog::buildRadioConnectionSection()
{
    auto* box = new QWidget;
    auto* col = new QVBoxLayout(box);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(8);

    // ── Current connection ──
    auto* curGroup = new QGroupBox(tr("Radio Connection"));
    auto* curGrid = new QGridLayout(curGroup);
    curGrid->setHorizontalSpacing(12);
    curGrid->setVerticalSpacing(4);
    curGrid->setColumnStretch(1, 1);
    curGrid->setColumnStretch(3, 1);
    auto* stateLbl = makeValueLabel(QString());
    auto* radioLbl = makeValueLabel(QString());
    auto* ipLbl = makeValueLabel(QString());
    auto* idLbl = makeValueLabel(QString());
    auto* fwLbl = makeValueLabel(QString());
    auto* localLbl = makeValueLabel(QString());
    auto addRow = [curGrid](int row, int column, const QString& name, QLabel* value) {
        auto* l = new QLabel(name);
        applyLabelStyle(l);
        curGrid->addWidget(l, row, column);
        curGrid->addWidget(value, row, column + 1);
    };
    addRow(0, 0, tr("State:"), stateLbl);
    addRow(0, 2, tr("Radio:"), radioLbl);
    addRow(1, 0, tr("IP Address:"), ipLbl);
    addRow(1, 2, tr("Radio ID:"), idLbl);
    addRow(2, 0, tr("Firmware:"), fwLbl);
    addRow(2, 2, tr("Local Interface:"), localLbl);
    col->addWidget(curGroup);

    auto refreshCurrent = [this, stateLbl, radioLbl, ipLbl, idLbl, fwLbl, localLbl]() {
        const bool on = m_model->isConnected();
        const RadioInfo info = m_model->lastRadioInfo();
        const auto dash = [](const QString& s) { return s.isEmpty() ? QStringLiteral("—") : s; };
        stateLbl->setText(on ? tr("Connected")
                             : m_model->isConnectAttemptInFlight() ? tr("Connecting…")
                                                                   : tr("Not connected"));
        if (!on && !m_model->isConnectAttemptInFlight()) {
            for (QLabel* l : {radioLbl, ipLbl, idLbl, fwLbl, localLbl})
                l->setText(QStringLiteral("—"));
            return;
        }
        const QString name = m_model->nickname().isEmpty() ? m_model->model() : m_model->nickname();
        radioLbl->setText(dash(name == m_model->model() || m_model->model().isEmpty()
                                   ? name : QStringLiteral("%1 (%2)").arg(name, m_model->model())));
        ipLbl->setText(dash(info.address.isNull() ? m_model->ip() : info.address.toString()));
        idLbl->setText(dash(info.serial.isEmpty() ? m_model->serial() : info.serial));
        fwLbl->setText(dash(m_model->softwareVersion()));
        localLbl->setText(dash(info.sessionBindAddress.isNull() ? QString()
                                                                : info.sessionBindAddress.toString()));
    };
    refreshCurrent();
    connect(m_model, &RadioModel::connectionStateChanged, curGroup,
            [refreshCurrent](bool) { refreshCurrent(); });
    connect(m_model, &RadioModel::infoChanged, curGroup, [refreshCurrent]() { refreshCurrent(); });

    // ── Radios on the network ──
    auto* listGroup = new QGroupBox(tr("Radios on the Network"));
    auto* lv = new QVBoxLayout(listGroup);
    lv->setSpacing(6);
    auto* tree = new QTreeWidget;
    tree->setObjectName(QStringLiteral("networkRadioList"));
    tree->setColumnCount(4);
    tree->setHeaderLabels({tr("Name"), tr("Model"), tr("Address"), tr("Status")});
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    tree->setMinimumHeight(110);
    lv->addWidget(tree);
    auto* btnRow = new QHBoxLayout;
    auto* startBtn = new QPushButton(tr("Start"));
    startBtn->setObjectName(QStringLiteral("networkRadioStartStop"));
    auto* searchBtn = new QPushButton(tr("Search Again"));
    btnRow->addWidget(startBtn);
    btnRow->addWidget(searchBtn);
    btnRow->addStretch(1);
    lv->addLayout(btnRow);
    auto* listHint = new QLabel(tr("Start connects this copy of the program to the selected radio "
                                   "(the same as its tab in the title bar); Stop disconnects it."));
    listHint->setWordWrap(true);
    setTone(listHint, Tone::Hint);
    lv->addWidget(listHint);
    col->addWidget(listGroup);

    // ── Radio by IP address ──
    auto* ipGroup = new QGroupBox(tr("Radio by IP Address"));
    auto* iv = new QVBoxLayout(ipGroup);
    iv->setSpacing(6);
    auto* ipRow = new QHBoxLayout;
    auto* ipEdit = new QLineEdit;
    ipEdit->setObjectName(QStringLiteral("networkRadioIpEdit"));
    ipEdit->setPlaceholderText(tr("IPv4 address, e.g. 192.168.1.108"));
    auto* lookBtn = new QPushButton(tr("Look for a Radio There"));
    ipRow->addWidget(ipEdit, 1);
    ipRow->addWidget(lookBtn);
    iv->addLayout(ipRow);
    auto* addrList = new QTreeWidget;
    addrList->setObjectName(QStringLiteral("networkRadioAddressList"));
    addrList->setColumnCount(1);
    addrList->setHeaderLabels({tr("Addresses asked directly")});
    addrList->setRootIsDecorated(false);
    addrList->setMaximumHeight(90);
    iv->addWidget(addrList);
    auto* removeRow = new QHBoxLayout;
    auto* removeBtn = new QPushButton(tr("Stop Looking There"));
    removeRow->addWidget(removeBtn);
    removeRow->addStretch(1);
    iv->addLayout(removeRow);
    auto* ipHint = new QLabel(tr("For a radio that the search does not find (another subnet, a router "
                                 "in between): its address is asked directly on every search, and the "
                                 "radio then appears in the list above and in the title bar."));
    ipHint->setWordWrap(true);
    setTone(ipHint, Tone::Hint);
    iv->addWidget(ipHint);
    col->addWidget(ipGroup);

    for (auto* lbl : box->findChildren<QLabel*>())
        if (!hasTone(lbl))
            applyLabelStyle(lbl);

    auto statusText = [](RadioTabStatus st) {
        switch (st) {
        case RadioTabStatus::Connected: return tr("Connected");
        case RadioTabStatus::InUse:     return tr("In use");
        case RadioTabStatus::Available: break;
        }
        return tr("Available");
    };
    auto updateStartBtn = [tree, startBtn]() {
        QTreeWidgetItem* it = tree->currentItem();
        startBtn->setEnabled(it != nullptr);
        const bool connected = it && it->data(0, Qt::UserRole + 1).toInt()
                                         == int(RadioTabStatus::Connected);
        startBtn->setText(connected ? tr("Stop") : tr("Start"));
    };
    auto refreshLists = [this, tree, addrList, statusText, updateStartBtn]() {
        const QString keep = tree->currentItem() ? tree->currentItem()->data(0, Qt::UserRole).toString()
                                                 : QString();
        tree->clear();
        addrList->clear();
        if (!m_radioTabSource) {
            updateStartBtn();
            return;
        }
        for (const RadioTabEntry& e : m_radioTabSource->discoveredRadios()) {
            auto* it = new QTreeWidgetItem(tree);
            it->setText(0, e.name);
            it->setText(1, e.model);
            it->setText(2, e.transport);
            it->setText(3, statusText(e.status));
            it->setData(0, Qt::UserRole, e.id);
            it->setData(0, Qt::UserRole + 1, int(e.status));
            if (e.id == keep)
                tree->setCurrentItem(it);
        }
        for (int c = 0; c < 4; ++c)
            tree->resizeColumnToContents(c);
        for (const QString& a : m_radioTabSource->manualAddresses()) {
            auto* it = new QTreeWidgetItem(addrList);
            it->setText(0, a);
        }
        updateStartBtn();
    };
    refreshLists();
    if (m_radioTabSource)
        connect(m_radioTabSource, &RadioTabBar::discoveredRadiosChanged, tree,
                [refreshLists]() { refreshLists(); });
    connect(tree, &QTreeWidget::currentItemChanged, startBtn,
            [updateStartBtn](QTreeWidgetItem*, QTreeWidgetItem*) { updateStartBtn(); });
    auto startStop = [this, tree]() {
        if (QTreeWidgetItem* it = tree->currentItem())
            emit radioStartStopRequested(it->data(0, Qt::UserRole).toString());
    };
    connect(startBtn, &QPushButton::clicked, this, startStop);
    connect(tree, &QTreeWidget::itemDoubleClicked, this,
            [startStop](QTreeWidgetItem*, int) { startStop(); });
    connect(searchBtn, &QPushButton::clicked, this, [this]() { emit radioRescanRequested(); });
    auto look = [this, ipEdit]() {
        const QString text = ipEdit->text().trimmed();
        QHostAddress address;
        if (text.count(QLatin1Char('.')) != 3 || !address.setAddress(text)
            || address.protocol() != QAbstractSocket::IPv4Protocol) {
            ipEdit->setFocus(Qt::OtherFocusReason);
            ipEdit->selectAll();
            return;
        }
        const QString canonical = address.toString();
        if (m_radioTabSource && m_radioTabSource->manualAddresses().contains(canonical))
            return;   // asked already (the request toggles)
        emit radioAddressRequested(canonical);
        ipEdit->clear();
    };
    connect(lookBtn, &QPushButton::clicked, this, look);
    connect(ipEdit, &QLineEdit::returnPressed, this, look);
    connect(removeBtn, &QPushButton::clicked, this, [this, addrList]() {
        if (QTreeWidgetItem* it = addrList->currentItem())
            emit radioAddressRequested(it->text(0));   // the request toggles: removes it
    });
    return box;
}

QWidget* RadioSetupDialog::buildNetworkTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }

    // Build 1093: the radio connection, for a radio without the Flex network
    // read-back (the openHPSDR radios).
    if (!m_model->uiCapabilities().hasNetworkConfigurationReadback)
        vbox->addWidget(buildRadioConnectionSection());

    // Network group
    {
        auto* group = new QGroupBox("Network");
        m_networkIdentityGroup = group;
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);

        grid->addWidget(new QLabel("IP Address:"), 0, 0);
        auto* ipLbl = makeValueLabel(displayOrDash(m_model->ip()));
        grid->addWidget(makeCopyableValueLabel(QStringLiteral("IP Address"), ipLbl), 0, 1);

        grid->addWidget(new QLabel("Subnet Mask:"), 0, 2);
        auto* maskLbl = makeValueLabel(displayOrDash(m_model->netmask()));
        grid->addWidget(makeCopyableValueLabel(QStringLiteral("Subnet Mask"), maskLbl), 0, 3);

        grid->addWidget(new QLabel("MAC Address:"), 1, 0);
        auto* macLbl = makeValueLabel(displayOrDash(m_model->mac()));
        grid->addWidget(makeCopyableValueLabel(QStringLiteral("MAC Address"), macLbl), 1, 1);

        grid->addWidget(new QLabel("Default Gateway:"), 1, 2);
        auto* gatewayLbl = makeValueLabel(displayOrDash(m_model->gateway()));
        grid->addWidget(makeCopyableValueLabel(QStringLiteral("Default Gateway"), gatewayLbl), 1, 3);

        grid->addWidget(new QLabel("Network Name:"), 2, 0);
        auto* networkNameLbl = makeValueLabel(displayOrDash(m_model->networkName()));
        // In the left pair's column, so its copy button lines up with theirs.
        grid->addWidget(makeCopyableValueLabel(QStringLiteral("Network Name"), networkNameLbl),
                        2, 1);

        connect(m_model, &RadioModel::infoChanged, this,
                [this, ipLbl, maskLbl, macLbl, gatewayLbl, networkNameLbl] {
            ipLbl->setText(displayOrDash(m_model->ip()));
            maskLbl->setText(displayOrDash(m_model->netmask()));
            macLbl->setText(displayOrDash(m_model->mac()));
            gatewayLbl->setText(displayOrDash(m_model->gateway()));
            networkNameLbl->setText(displayOrDash(m_model->networkName()));
        });

        for (auto* lbl : group->findChildren<QLabel*>())
            if (!hasTone(lbl)) applyLabelStyle(lbl);

        vbox->addWidget(group);
    }

    // Advanced group
    {
        auto* group = new QGroupBox("Advanced");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        // ANAN-100D port (operator, 31.10): the FlexRadio rows of this group
        // -- Enforce Private IP, Network MTU, VITA-49 RX buffer -- are gone.
        // Built (updateRadioCapabilityVisibility() addresses them) inside a
        // hidden holder, so they never show.
        auto* flexHidden = new QWidget(group);
        flexHidden->hide();
        auto* flexGrid = new QGridLayout(flexHidden);

        m_privateIpPolicyLabel = new QLabel("Enforce Private IP Connections:");
        flexGrid->addWidget(m_privateIpPolicyLabel, 0, 0);
        auto* enforceBtn = new QPushButton(m_model->enforcePrivateIp() ? "Enabled" : "Disabled");
        enforceBtn->setCheckable(true);
        enforceBtn->setChecked(m_model->enforcePrivateIp());
        connect(enforceBtn, &QPushButton::toggled, this, [this, enforceBtn](bool on) {
            enforceBtn->setText(on ? "Enabled" : "Disabled");
            m_model->requestRadioSetup({SetupField::PrivateIpPolicy, on});
        });
        m_privateIpPolicyControl = enforceBtn;
        flexGrid->addWidget(enforceBtn, 0, 1);

        // 128-bit hex token generator — plenty for a local same-user secret.
        // global() is only a securely *seeded* general-purpose PRNG (Xoshiro),
        // whose stream is recoverable from enough output; system() is the OS
        // CSPRNG Qt documents for keys and secrets (#4181).
        auto genToken = []() -> QString {
            quint64 a = QRandomGenerator::system()->generate64();
            quint64 b = QRandomGenerator::system()->generate64();
            return QStringLiteral("%1%2")
                .arg(a, 16, 16, QLatin1Char('0'))
                .arg(b, 16, 16, QLatin1Char('0'));
        };
        // The token field is created here (before the toggle) so the toggle's
        // enable handler can auto-fill it — enabling the bridge without a
        // token would leave it open, which defeats the point. The token lives
        // in the OS secret store and reads ASYNCHRONOUSLY; tokenLoaded gates
        // the auto-mint so a toggle fired before the read lands can't clobber
        // an existing token.
        auto* tokenEdit = new QLineEdit;
        tokenEdit->setReadOnly(true);
        tokenEdit->setPlaceholderText("(loading…)");
        tokenEdit->setToolTip(
            "Export this as AETHER_MCP_TOKEN only in the shell session that\n"
            "launches your AI assistant, without recording it in shell history.\n"
            "Never put it in an MCP config file or a shell profile.\n"
            "Only a client holding this token can drive the radio.\n"
            "Stored in your OS secret store. See\n"
            + DocsLinks::automationBridge());
        auto tokenLoaded = std::make_shared<bool>(false);
        AutomationBridgeSettings::loadToken(this,
            [tokenEdit, tokenLoaded](const QString& tok) {
                tokenEdit->setText(tok);
                tokenEdit->setPlaceholderText(
                    "(none — enable the bridge or click Rotate)");
                *tokenLoaded = true;
            });

        // Agent automation bridge (#3646) — the endpoint MCP clients (AI
        // coding assistants) connect to for validating changes against the
        // running app. Off by default; the operator opts in here. The
        // AETHER_AUTOMATION launch env var still force-enables it regardless
        // of this toggle (headless/CI path), so we reflect either source.
        {
            grid->addWidget(new QLabel("Agent Automation (MCP):"), 1, 0);
            const bool bridgeOn = AutomationBridgeSettings::enabled()
                || AutomationBridgeSettings::envForced();
            auto* mcpBtn = new QPushButton(bridgeOn ? "Enabled" : "Disabled");
            mcpBtn->setCheckable(true);
            mcpBtn->setChecked(bridgeOn);
            mcpBtn->setToolTip(
                "Enable the in-app automation bridge so an AI coding assistant "
                "(via the MCP server, tools/aether_mcp.py) can introspect and\n"
                "drive this app to validate changes. Off by default. Transmit-"
                "keying controls stay blocked unless the app is launched with\n"
                "AETHER_AUTOMATION_ALLOW_TX. See\n"
                + DocsLinks::automationBridge());
            // Env-var force-enable wins and can't be turned off from the UI —
            // make that visible rather than letting a toggle silently no-op.
            if (AutomationBridgeSettings::envForced()) {
                mcpBtn->setEnabled(false);
                mcpBtn->setToolTip(mcpBtn->toolTip()
                    + "\n\nForced on by the AETHER_AUTOMATION launch environment variable.");
            }
            m_automationBridgeBtn = mcpBtn;
            connect(mcpBtn, &QPushButton::toggled, this,
                    [this, mcpBtn, tokenEdit, genToken, tokenLoaded](bool on) {
                mcpBtn->setText(on ? "Enabled" : "Disabled");
                // Persist the click as the operator's INTENT right away, so a
                // quit or a reopened dialog during the async token read still
                // sees it. Enabling is not the same as listening, though: the
                // socket only binds once the read lands, so
                // MainWindow::startAutomationBridge() records the real outcome
                // (AutomationBridgeSettings::recordStartOutcome) even if this
                // dialog has closed — a failed bind clears the flag again
                // rather than leaving enabled=true with nothing listening and
                // every launch silently re-attempting the doomed start (#4181).
                AutomationBridgeSettings::setEnabled(on);
                // Enabling with no token yet → mint one so the bridge is never
                // exposed without auth. Only when the async token read has
                // landed (tokenLoaded) so we can't clobber an existing token.
                if (on && *tokenLoaded && tokenEdit->text().isEmpty()) {
                    const QString tok = genToken();
                    tokenEdit->setText(tok);
                    AutomationBridgeSettings::saveToken(tok);
                    QGuiApplication::clipboard()->setText(tok);
                    emit automationBridgeTokenRotated(tok);
                }
                emit automationBridgeToggled(on);
            });
            grid->addWidget(mcpBtn, 1, 1);
        }

        // Access token row — display the shared secret with Copy + Rotate.
        // Rotate makes a new token and applies it immediately, locking out any
        // client still using the old one.
        {
            grid->addWidget(new QLabel("Access Token:"), 2, 0);
            auto* tokenRow = new QWidget;
            auto* tokLay = new QHBoxLayout(tokenRow);
            tokLay->setContentsMargins(0, 0, 0, 0);
            tokLay->setSpacing(6);

            auto* copyBtn = new QPushButton("Copy");
            auto* rotateBtn = new QPushButton("Rotate");
            copyBtn->setToolTip("Copy the token to the clipboard.");
            rotateBtn->setToolTip(
                "Generate a new token and apply it immediately. Any client still\n"
                "using the old token is locked out until you update its config.");

            connect(copyBtn, &QPushButton::clicked, this, [tokenEdit]() {
                if (!tokenEdit->text().isEmpty())
                    QGuiApplication::clipboard()->setText(tokenEdit->text());
            });
            connect(rotateBtn, &QPushButton::clicked, this,
                    [this, tokenEdit, genToken]() {
                const QString tok = genToken();
                tokenEdit->setText(tok);
                AutomationBridgeSettings::saveToken(tok);
                QGuiApplication::clipboard()->setText(tok);
                emit automationBridgeTokenRotated(tok);
            });

            tokLay->addWidget(tokenEdit, 1);
            tokLay->addWidget(copyBtn);
            tokLay->addWidget(rotateBtn);
            grid->addWidget(tokenRow, 2, 1);
        }

        // Allow TX via MCP — the transmit-keying guard. Off by default; the
        // bridge refuses MOX/PTT/TUNE/ATU/CWX unless this (or the
        // AETHER_AUTOMATION_ALLOW_TX env var) is set. Checking the box the
        // first time raises a confirmation with the operator-responsibility
        // warning; once confirmed the choice persists and is not re-prompted.
        {
            grid->addWidget(new QLabel("Allow TX via MCP:"), 3, 0);
            auto* txCheck = new QCheckBox("Enable transmit control");
            const bool envForcesTx = qEnvironmentVariableIsSet("AETHER_AUTOMATION_ALLOW_TX");
            const bool envBlocksTx = qEnvironmentVariableIsSet("AETHER_AUTOMATION_NO_TX");
            txCheck->setChecked(!envBlocksTx
                                && (AutomationBridgeSettings::txAllowed() || envForcesTx));
            txCheck->setToolTip(
                "Let an MCP client key the transmitter (MOX/PTT/TUNE/ATU/CWX).\n"
                "OFF by default — the bridge blocks all transmit-keying otherwise.\n"
                "Bridge-originated TX is limited by a force-unkey watchdog. You are\n"
                "responsible for anything transmitted. See\n"
                + DocsLinks::automationBridge());
            if (envBlocksTx) {
                txCheck->setEnabled(false);
                txCheck->setToolTip(txCheck->toolTip()
                    + "\n\nPinned off by the AETHER_AUTOMATION_NO_TX launch variable.");
            } else if (envForcesTx) {
                txCheck->setEnabled(false);
                txCheck->setToolTip(txCheck->toolTip()
                    + "\n\nForced on by the AETHER_AUTOMATION_ALLOW_TX launch variable.");
            }
            connect(txCheck, &QCheckBox::toggled, this, [this, txCheck](bool on) {
                const QPointer<RadioSetupDialog> self(this);
                const QPointer<QCheckBox> txCheckGuard(txCheck);
                if (on && !AutomationBridgeSettings::txAck()) {
                    // First-time enable → confirm. Operator must acknowledge.
                    ScopedChildWidget<QMessageBox> boxOwner(this);
                    QMessageBox& box = *boxOwner.get();
                    box.setIcon(QMessageBox::Warning);
                    box.setWindowTitle("Allow TX via MCP?");
                    box.setText("Allow an AI assistant / MCP client to key the transmitter?");
                    box.setInformativeText(
                        "This lets any MCP client holding the access token drive "
                        "transmit-keying controls — MOX/PTT, TUNE, the ATU, and CWX "
                        "send — on your radio. Automated software will be able to put "
                        "a signal on the air.\n\n"
                        "A force-unkey watchdog limits bridge-originated TX, but it is "
                        "a backstop, not a guarantee. You, the operator, are "
                        "ultimately responsible for all transmissions from your station "
                        "— including their content, timing, frequency, power, and "
                        "compliance with your license and local regulations.\n\n"
                        "Only enable this if you understand and accept that "
                        "responsibility. You can turn it off again at any time.");
                    auto* confirm = box.addButton("Confirm — allow TX", QMessageBox::AcceptRole);
                    box.addButton("Cancel", QMessageBox::RejectRole);
                    box.setDefaultButton(qobject_cast<QPushButton*>(box.buttons().value(1)));
                    box.exec();
                    if (!self || !txCheckGuard || !boxOwner) {
                        return;
                    }
                    if (box.clickedButton() != confirm) {
                        // Cancelled — revert without persisting or emitting.
                        QSignalBlocker blocker(txCheckGuard.data());
                        txCheckGuard->setChecked(false);
                        return;
                    }
                    // Confirmed — remember the acknowledgement so we never
                    // prompt again on a future enable.
                    AutomationBridgeSettings::setTxAck(true);
                }
                AutomationBridgeSettings::setTxAllowed(on);
                emit automationBridgeTxAllowedChanged(on);
            });
            grid->addWidget(txCheck, 3, 1);
        }

        // Observe only — the read-only gate (#4188 area 6). When checked, the
        // bridge refuses every mutating verb (set/invoke/connect/tune/capture…)
        // and answers only pure-introspection reads. Enforced in the bridge, so
        // no MCP client can flip it off. Lets the operator start the app, arm
        // observe-only, then start the MCP server for a look-but-don't-touch
        // session. An env override (AETHER_AUTOMATION_READONLY) pins it for
        // headless/CI runs.
        {
            grid->addWidget(new QLabel("Observe only:"), 4, 0);
            auto* roCheck = new QCheckBox("Read-only (block all driving)");
            roCheck->setObjectName(QStringLiteral("automationReadOnlyCheck"));
            const bool envForcesRo = qEnvironmentVariableIsSet("AETHER_AUTOMATION_READONLY");
            roCheck->setChecked(AutomationBridgeSettings::readOnly() || envForcesRo);
            roCheck->setToolTip(
                "Make the bridge observe-only: MCP clients can read state\n"
                "(ping/whoami/get/dumpTree/grab, read-only log and streams\n"
                "actions, floors, and hitTest)\n"
                "but every mutating verb is refused. Enforced in the app, so a\n"
                "client cannot bypass it. Toggle takes effect immediately on the\n"
                "running bridge. See\n"
                + DocsLinks::automationBridge());
            if (envForcesRo) {
                roCheck->setEnabled(false);
                roCheck->setToolTip(roCheck->toolTip()
                    + "\n\nForced on by the AETHER_AUTOMATION_READONLY launch variable.");
            }
            connect(roCheck, &QCheckBox::toggled, this, [this](bool on) {
                AutomationBridgeSettings::setReadOnly(on);
                emit automationBridgeReadOnlyChanged(on);
            });
            grid->addWidget(roCheck, 4, 1);
        }

        m_networkMtuLabel = new QLabel("Network MTU:");
        flexGrid->addWidget(m_networkMtuLabel, 5, 0);
        auto* mtuSpin = new QSpinBox;
        mtuSpin->setRange(kMinNetworkMtu, kMaxNetworkMtu);
        mtuSpin->setValue(m_model->networkMtuSetting());
        mtuSpin->setSuffix(" bytes");
        mtuSpin->setToolTip(QString("Maximum Transmission Unit for VITA-49 UDP packets.\n"
                                    "Default: %1 (compatible with most VPN/SD-WAN tunnels).\n"
                                    "Over Tailscale the radio is sent at most %2.")
                                .arg(kDefaultNetworkMtu)
                                .arg(kTailnetNetworkMtu));
        connect(mtuSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
            AppSettings::instance().setValue("NetworkMtu", QString::number(val));
            AppSettings::instance().save();
            // Over Tailscale the radio gets the capped value (#5949), never
            // more than the tunnel carries.
            m_model->requestRadioSetup({SetupField::NetworkMtu, val});
        });
        m_networkMtuControl = mtuSpin;
        // A four-digit value: its own width, not the token field's.
        mtuSpin->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        flexGrid->addWidget(mtuSpin, 5, 1, Qt::AlignLeft);

        // VITA-49 UDP receive buffer (SO_RCVBUF). Snap-to-preset slider; the
        // kernel clamps the grant at net.core.rmem_max, so we show the granted
        // size live (PanadapterStream::receiveBufferApplied) — the slider never
        // claims more than the system actually gives. (#3810)
        static const int kRcvBufPresets[] = {
            256 * 1024, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024, 4 * 1024 * 1024
        };
        constexpr int kRcvBufPresetCount = 5;
        auto fmtBytes = [](int b) -> QString {
            if (b >= 1024 * 1024)
                return QStringLiteral("%1 MB").arg(
                    QString::number(b / (1024.0 * 1024.0), 'g', 3));
            return QStringLiteral("%1 KB").arg(b / 1024);
        };

        m_vitaReceiveBufferLabel = new QLabel("VITA-49 RX buffer:");
        flexGrid->addWidget(m_vitaReceiveBufferLabel, 6, 0);
        auto* bufRow = new QWidget;
        auto* bufLay = new QHBoxLayout(bufRow);
        bufLay->setContentsMargins(0, 0, 0, 0);
        bufLay->setSpacing(8);
        auto* bufSlider = new QSlider(Qt::Horizontal);
        bufSlider->setRange(0, kRcvBufPresetCount - 1);
        bufSlider->setSingleStep(1);
        bufSlider->setPageStep(1);
        bufSlider->setTickPosition(QSlider::TicksBelow);
        bufSlider->setTickInterval(1);
        bufSlider->setToolTip(
            "Kernel receive buffer for the VITA-49 stream socket.\n"
            "Larger absorbs panadapter/waterfall bursts so they aren't dropped\n"
            "(dropped packets look like network-stat dips). Default 4 MB.\n"
            "The system caps this at net.core.rmem_max — see the granted size.");
        // Initial position: smallest preset >= the persisted request.
        {
            const int cur = AetherSDR::NetworkSettings::vitaReceiveBufferBytes();
            int idx = kRcvBufPresetCount - 1;
            for (int i = 0; i < kRcvBufPresetCount; ++i)
                if (kRcvBufPresets[i] >= cur) { idx = i; break; }
            bufSlider->setValue(idx);
        }
        auto* bufValLabel = new QLabel(fmtBytes(kRcvBufPresets[bufSlider->value()]));
        bufValLabel->setMinimumWidth(48);
        bufLay->addWidget(bufSlider, 1);
        bufLay->addWidget(bufValLabel);
        m_vitaReceiveBufferControls = bufRow;
        flexGrid->addWidget(bufRow, 6, 1);

        auto* bufGrantedLabel = new QLabel;
        if (m_model && m_model->panStream()) {
            const int g = m_model->panStream()->grantedReceiveBufferBytes();
            bufGrantedLabel->setText(g > 0 ? QString("granted: %1").arg(fmtBytes(g))
                                           : QStringLiteral("granted: — (applies on connect)"));
        }
        m_vitaReceiveBufferStatus = bufGrantedLabel;
        flexGrid->addWidget(bufGrantedLabel, 7, 1);

        connect(bufSlider, &QSlider::valueChanged, this,
                [this, bufValLabel, fmtBytes](int idx) {
            const int bytes = kRcvBufPresets[std::clamp(idx, 0, kRcvBufPresetCount - 1)];
            bufValLabel->setText(fmtBytes(bytes));
            AetherSDR::NetworkSettings::setVitaReceiveBufferBytes(bytes);
            // Re-apply live on the network worker thread (the socket lives there).
            if (m_model && m_model->panStream()) {
                QMetaObject::invokeMethod(
                    m_model->panStream(),
                    [stream = m_model->panStream(), bytes]() {
                        stream->setReceiveBufferSizeBytes(bytes);
                    });
            }
        });
        // Live granted-size feedback (cross-thread → queued).
        if (m_model && m_model->panStream()) {
            connect(m_model->panStream(), &PanadapterStream::receiveBufferApplied, this,
                    [bufGrantedLabel, fmtBytes](int requested, int granted) {
                QString t = QString("granted: %1").arg(fmtBytes(granted));
                if (granted < requested)
                    t += QStringLiteral("  (capped by net.core.rmem_max)");
                bufGrantedLabel->setText(t);
            });
        }

        for (auto* lbl : group->findChildren<QLabel*>())
            if (!hasTone(lbl)) applyLabelStyle(lbl);

        updateRadioCapabilityVisibility();

        vbox->addWidget(group);
    }

    // DHCP / Static IP group. ANAN fork build 1091: only for a radio whose
    // IP configuration can be changed from here (a Flex); greyed out it read
    // as a setting of this radio.
    {
        QGroupBox* ipGroup = buildIpConfigGroup();
        ipGroup->setVisible(m_model->uiCapabilities().hasClientNetworkConfig);
        vbox->addWidget(ipGroup);
    }

    vbox->addStretch(1);
    return page;
}

// Extracted to reduce lambda nesting depth in buildNetworkTab()
// (avoids GCC 13 internal compiler error on Ubuntu 24.04)
QGroupBox* RadioSetupDialog::buildIpConfigGroup()
{
    auto* group = new QGroupBox("IP Configuration");
    auto* gvbox = new QVBoxLayout(group);
    gvbox->setSpacing(6);

    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(4);

    const bool isStatic = m_model->hasStaticIp();
    const bool canConfigure = m_model->backendCapabilities().hasClientNetworkConfig;
    const QString unavailableTip = tr("Changing the radio's IP configuration is not supported by this radio.");

    auto* dhcpBtn = new QPushButton("DHCP");
    m_ipDhcpButton = dhcpBtn;
    dhcpBtn->setCheckable(true);
    dhcpBtn->setChecked(!isStatic);
    dhcpBtn->setEnabled(canConfigure);
    dhcpBtn->setToolTip(canConfigure ? QString() : unavailableTip);
    setButtonRole(dhcpBtn, ButtonRole::Select);
    btnRow->addWidget(dhcpBtn);

    auto* staticBtn = new QPushButton("Static");
    m_ipStaticButton = staticBtn;
    staticBtn->setCheckable(true);
    staticBtn->setChecked(isStatic);
    staticBtn->setEnabled(canConfigure);
    staticBtn->setToolTip(dhcpBtn->toolTip());
    setButtonRole(staticBtn, ButtonRole::Select);
    btnRow->addWidget(staticBtn);

    btnRow->addStretch(1);

    // Mode, then the three addresses, captioned in one column like every
    // other group; an address field is sized for 255.255.255.255.
    auto* fieldsGrid = new QGridLayout;
    fieldsGrid->setHorizontalSpacing(8);
    fieldsGrid->setVerticalSpacing(6);
    fieldsGrid->addWidget(new QLabel("Mode:"), 0, 0);
    fieldsGrid->addLayout(btnRow, 0, 1);

    fieldsGrid->addWidget(new QLabel("IP Address:"), 1, 0);
    auto* staticIp = new QLineEdit(isStatic ? m_model->staticIp() : m_model->ip());
    m_staticIpEdit = staticIp;
    staticIp->setEnabled(canConfigure && isStatic);
    fieldsGrid->addWidget(staticIp, 1, 1);

    fieldsGrid->addWidget(new QLabel("Mask:"), 2, 0);
    auto* staticMask = new QLineEdit(isStatic ? m_model->staticNetmask() : m_model->netmask());
    m_staticMaskEdit = staticMask;
    staticMask->setEnabled(canConfigure && isStatic);
    fieldsGrid->addWidget(staticMask, 2, 1);

    fieldsGrid->addWidget(new QLabel("Gateway:"), 3, 0);
    auto* staticGw = new QLineEdit(isStatic ? m_model->staticGateway() : m_model->gateway());
    m_staticGatewayEdit = staticGw;
    staticGw->setEnabled(canConfigure && isStatic);
    fieldsGrid->addWidget(staticGw, 3, 1);
    for (QLineEdit* edit : {staticIp, staticMask, staticGw})
        edit->setFixedWidth(180);

    gvbox->addLayout(fieldsGrid);
    for (auto* lbl : group->findChildren<QLabel*>())
        if (!hasTone(lbl)) applyLabelStyle(lbl);

    auto* applyBtn = new QPushButton("Apply");
    m_ipApplyButton = applyBtn;
    m_ipConfigPresentation.sessionKey = m_model->isConnected()
        ? QStringLiteral("%1:%2").arg(m_model->family(), m_model->serial())
        : QString();
    m_ipConfigPresentation.canConfigure = canConfigure;
    applyBtn->setEnabled(false);
    applyBtn->setToolTip(canConfigure ? QString() : unavailableTip);
    applyBtn->setAccessibleDescription(applyBtn->toolTip());
    fieldsGrid->addWidget(applyBtn, 4, 1, Qt::AlignLeft);

    const auto validateInputs = [this, dhcpBtn, staticIp, staticMask, staticGw, applyBtn](bool edited) {
        if (!m_ipConfigPresentation.canConfigure) { applyBtn->setEnabled(false); return; }
        QString firstError;
        const auto explain = [&firstError](QLineEdit* edit, const QString& error) {
            edit->setToolTip(error);
            edit->setAccessibleDescription(error.isEmpty() ? QStringLiteral("Complete IPv4 address.") : error);
            if (firstError.isEmpty()) { firstError = error; }
        };
        if (!dhcpBtn->isChecked()) {
            const QHostAddress address(staticIp->text());
            const QHostAddress gateway(staticGw->text());
            const QHostAddress mask(staticMask->text());
            explain(staticIp, staticIp->text().count(QLatin1Char('.')) == 3 && address.protocol() == QAbstractSocket::IPv4Protocol
                ? QString() : QStringLiteral("Enter a complete IPv4 address."));
            explain(staticGw, staticGw->text().count(QLatin1Char('.')) == 3 && gateway.protocol() == QAbstractSocket::IPv4Protocol
                ? QString() : QStringLiteral("Enter a complete IPv4 gateway address."));
            const quint32 host = ~mask.toIPv4Address();
            const bool validMask = staticMask->text().count(QLatin1Char('.')) == 3 && mask.protocol() == QAbstractSocket::IPv4Protocol
                && mask.toIPv4Address() != 0 && (host & (host + 1)) == 0;
            explain(staticMask, validMask ? QString() : QStringLiteral("Enter a nonzero contiguous IPv4 subnet mask."));
        } else {
            for (QLineEdit* edit : {staticIp, staticMask, staticGw}) { explain(edit, {}); }
        }
        if (edited || !firstError.isEmpty()) { applyBtn->setEnabled(firstError.isEmpty()); }
        applyBtn->setToolTip(firstError);
        applyBtn->setAccessibleDescription(firstError);
    };
    m_validateIpConfig = validateInputs;
    for (QLineEdit* edit : {staticIp, staticMask, staticGw}) {
        connect(edit, &QLineEdit::textChanged, this, [validateInputs](const QString&) { validateInputs(true); });
    }

    connect(dhcpBtn, &QPushButton::clicked, this,
            [dhcpBtn, staticBtn, staticIp, staticMask, staticGw, validateInputs] {
        dhcpBtn->setChecked(true);
        staticBtn->setChecked(false);
        staticIp->setEnabled(false);
        staticMask->setEnabled(false);
        staticGw->setEnabled(false);
        validateInputs(true);
    });
    connect(staticBtn, &QPushButton::clicked, this,
            [dhcpBtn, staticBtn, staticIp, staticMask, staticGw, validateInputs] {
        dhcpBtn->setChecked(false);
        staticBtn->setChecked(true);
        staticIp->setEnabled(true);
        staticMask->setEnabled(true);
        staticGw->setEnabled(true);
        validateInputs(true);
    });
    connect(applyBtn, &QPushButton::clicked, this,
            [this, dhcpBtn, staticIp, staticMask, staticGw, applyBtn, validateInputs] {
        validateInputs(false);
        if (!applyBtn->isEnabled()) { return; }
        if (dhcpBtn->isChecked()) {
            m_model->requestRadioSetup({SetupField::Dhcp, std::monostate{}});
            qDebug() << "RadioSetupDialog: network set to DHCP";
        } else {
            const StaticNetwork network{QHostAddress(staticIp->text()),
                                        QHostAddress(staticGw->text()),
                                        QHostAddress(staticMask->text())};
            const RadioSetupRequest request{SetupField::StaticNetwork, network};
            if (!request.valid() || m_model->requestRadioSetup(request)
                == ReceiveDispatch::Unsupported) { return; }
            qDebug() << "RadioSetupDialog: static IP requested";
        }
        applyBtn->setEnabled(false);
    });

    return group;
}
QWidget* RadioSetupDialog::buildGpsTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }

    // GPS installed status
    {
        const bool installed = m_model->hasGpsSetupHardware();
        auto* statusLbl = new QLabel(installed ? "GPS is installed" : "GPS is not installed");
        setTone(statusLbl, installed ? Tone::Ok : Tone::Error);
        statusLbl->setAlignment(Qt::AlignCenter);
        vbox->addWidget(statusLbl);
        vbox->addSpacing(16);
    }

    // GPS data grid
    {
        auto* grid = new QGridLayout;
        grid->setSpacing(8);

        auto addField = [&](int row, int col, const QString& label, const QString& value) {
            auto* lbl = new QLabel(label);
            applyLabelStyle(lbl);
            grid->addWidget(lbl, row, col * 2);
            auto* val = makeValueLabel(value);
            grid->addWidget(val, row, col * 2 + 1);
        };

        addField(0, 0, "Latitude:",     m_model->gpsLat());
        addField(0, 1, "Longitude:",    m_model->gpsLon());
        addField(1, 0, "Grid Square:",  m_model->gpsGrid());
        addField(1, 1, "Altitude:",     m_model->gpsAltitude());
        addField(2, 0, "Sat Tracked:",  QString::number(m_model->gpsTracked()));
        addField(2, 1, "Sat Visible:",  QString::number(m_model->gpsVisible()));
        addField(3, 0, "Speed:",        m_model->gpsSpeed());
        addField(3, 1, "Freq Error:",   m_model->gpsFreqError());
        addField(4, 0, "Status:",       m_model->gpsStatus());
        addField(4, 1, "UTC Time:",     m_model->gpsTime());

        vbox->addLayout(grid);
    }

    vbox->addStretch(1);
    return page;
}
QWidget* RadioSetupDialog::buildPhoneCwTab()
{
    auto& tx = m_model->transmitModel();
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }


    auto mkTogBtn = [&](const QString& text, bool checked) {
        auto* btn = new QPushButton(text);
        btn->setCheckable(true);
        btn->setChecked(checked);
        setButtonRole(btn, ButtonRole::Select);
        return btn;
    };

    // Microphone group
    {
        auto* group = new QGroupBox("Microphone");
        auto* grid = new QGridLayout(group);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        grid->setColumnStretch(2, 1);

        constexpr int kMicControlButtonWidth = 104;
        auto addMicRow = [&](int row, const QString& labelText, QPushButton* button) {
            auto* label = new QLabel(labelText);
            applyLabelStyle(label);
            label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            button->setMinimumWidth(kMicControlButtonWidth);
            button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            grid->addWidget(label, row, 0);
            grid->addWidget(button, row, 1);
        };

        // ANAN fork build 1090 (operator, 17.12: "remove that extra button
        // from Audio"): mic bias here is the Flex radio's command; an ANAN
        // takes it from "Mic bias" on its model page (the boards with the
        // Orion microphone connector), so the row is shown for Flex only.
        const bool flexBias = m_model && m_model->usesFlexCommandPlane();
        QPushButton* biasBtn = nullptr;
        if (flexBias) {
            biasBtn = mkTogBtn("BIAS", tx.micBias());
            connect(biasBtn, &QPushButton::toggled, this, [this](bool on) {
                m_model->transmitModel().setMicBias(on);
            });
        }
        auto* boostBtn = mkTogBtn("+20dB", tx.micBoost());
        connect(boostBtn, &QPushButton::toggled, this, [this](bool on) {
            m_model->transmitModel().setMicBoost(on);
        });
        auto* metBtn = mkTogBtn(tx.metInRx() ? "Enabled" : "Disabled", tx.metInRx());
        connect(metBtn, &QPushButton::toggled, this, [this, metBtn](bool on) {
            metBtn->setText(on ? "Enabled" : "Disabled");
            m_model->requestRadioSetup({SetupField::MeterDuringReceive, on});
        });

        int micRow = 0;
        if (biasBtn)
            addMicRow(micRow++, "Mic Bias Voltage:", biasBtn);
        addMicRow(micRow++, "Mic +20 dB Boost:", boostBtn);
        addMicRow(micRow++, "Level Meter During Receive:", metBtn);

        vbox->addWidget(group);
    }

    // CW group
    {
        auto* group = new QGroupBox("CW");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        // The keyer controls commit through TransmitModel setters, never raw
        // wire text: the setter updates the model and emits phoneStateChanged
        // before sending, which is the only update on a backend that never
        // echoes `iambic`/`iambic_mode` (parsed only in
        // FlexBackend::decodeTransmitState) (#5256).
        // Iambic: Enabled | A | B
        auto* iamLbl = new QLabel("Iambic:");
        applyLabelStyle(iamLbl);
        grid->addWidget(iamLbl, 0, 0);
        auto* iamBtn = mkTogBtn(tx.cwIambic() ? "Enabled" : "Disabled", tx.cwIambic());
        connect(iamBtn, &QPushButton::toggled, this, [this, iamBtn](bool on) {
            iamBtn->setText(on ? "Enabled" : "Disabled");
            m_model->transmitModel().setCwIambic(on);
        });
        // Each row's related buttons share one cell, so they sit together
        // whatever their widths; the second label column starts after them.
        auto* iambicRow = new QHBoxLayout;
        iambicRow->setSpacing(6);
        iambicRow->addWidget(iamBtn);
        grid->addLayout(iambicRow, 0, 1);
        auto* modeA = mkTogBtn("A", tx.cwIambicMode() == 0);
        auto* modeB = mkTogBtn("B", tx.cwIambicMode() == 1);
        connect(modeA, &QPushButton::clicked, this, [this, modeA, modeB] {
            modeA->setChecked(true); modeB->setChecked(false);
            m_model->transmitModel().setCwIambicMode(0);
        });
        connect(modeB, &QPushButton::clicked, this, [this, modeA, modeB] {
            modeA->setChecked(false); modeB->setChecked(true);
            m_model->transmitModel().setCwIambicMode(1);
        });
        iambicRow->addWidget(modeA);
        iambicRow->addWidget(modeB);

        // Swap: Dot/Dash button
        auto* swapLbl = new QLabel("Swap:");
        applyLabelStyle(swapLbl);
        grid->addWidget(swapLbl, 0, 2);
        auto* swapBtn = mkTogBtn("Dot/Dash", tx.cwSwapPaddles());
        connect(swapBtn, &QPushButton::toggled, this, [this](bool on) {
            m_model->transmitModel().setCwSwapPaddles(on);
        });
        grid->addWidget(swapBtn, 0, 3);

        // Sideband: CWU | CWL
        auto* sbLbl = new QLabel("Sideband:");
        applyLabelStyle(sbLbl);
        grid->addWidget(sbLbl, 1, 0);
        auto* cwuBtn = mkTogBtn("CWU", !tx.cwlEnabled());
        auto* cwlBtn = mkTogBtn("CWL", tx.cwlEnabled());
        connect(cwuBtn, &QPushButton::clicked, this, [this, cwuBtn, cwlBtn] {
            cwuBtn->setChecked(true); cwlBtn->setChecked(false);
            m_model->transmitModel().setCwlEnabled(false);
        });
        connect(cwlBtn, &QPushButton::clicked, this, [this, cwuBtn, cwlBtn] {
            cwuBtn->setChecked(false); cwlBtn->setChecked(true);
            m_model->transmitModel().setCwlEnabled(true);
        });
        auto* sidebandRow = new QHBoxLayout;
        sidebandRow->setSpacing(6);
        sidebandRow->addWidget(cwuBtn);
        sidebandRow->addWidget(cwlBtn);
        grid->addLayout(sidebandRow, 1, 1);

        // CWX: Sync
        auto* cwxLbl = new QLabel("CWX:");
        applyLabelStyle(cwxLbl);
        grid->addWidget(cwxLbl, 1, 2);
        auto* syncBtn = mkTogBtn("Sync", tx.syncCwx());
        connect(syncBtn, &QPushButton::toggled, this, [this](bool on) {
            m_model->requestRadioSetup({SetupField::SyncCwx, on});
        });
        grid->addWidget(syncBtn, 1, 3);

        // CW Decode — independent RX / TX toggles (#2417).  RX keeps the
        // legacy behaviour of decoding the received CW slice; TX decodes
        // the operator's own keying via the client-side sidetone, useful
        // as a self-training tool for paddle / bug timing.  MainWindow
        // re-evaluates run state and the AudioEngine TX-decode tap on
        // dialog close via refreshCwDecodeState().
        auto* decodeLbl = new QLabel("Decode:");
        applyLabelStyle(decodeLbl);
        grid->addWidget(decodeLbl, 2, 2);
        auto* rxDecodeBtn = mkTogBtn("RX", CwDecodeSettings::rxEnabled());
        auto* txDecodeBtn = mkTogBtn("TX", CwDecodeSettings::txEnabled());
        connect(rxDecodeBtn, &QPushButton::toggled, this, [](bool on) {
            CwDecodeSettings::setRxEnabled(on);
        });
        connect(txDecodeBtn, &QPushButton::toggled, this, [](bool on) {
            CwDecodeSettings::setTxEnabled(on);
        });
        auto* decodeRow = new QHBoxLayout;
        decodeRow->setSpacing(6);
        decodeRow->addWidget(rxDecodeBtn);
        decodeRow->addWidget(txDecodeBtn);
        grid->addLayout(decodeRow, 2, 3);



        vbox->addWidget(group);
    }

    // Digital group
    {
        auto* group = new QGroupBox("Digital");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* markLbl = new QLabel("RTTY Mark Default:");
        applyLabelStyle(markLbl);
        grid->addWidget(markLbl, 0, 0);
        auto* markEdit = new QLineEdit(QString::number(m_model->rttyMarkDefault()));
        markEdit->setFixedWidth(60);
        connect(markEdit, &QLineEdit::editingFinished, this, [this, markEdit] {
            bool valid = false;
            const int hz = markEdit->text().toInt(&valid);
            if (valid) { m_model->requestRadioSetup({SetupField::RttyMarkDefaultHz, hz}); }
        });
        grid->addWidget(markEdit, 0, 1);

        // RTTY Decode — the operator's explicit "I want the decoder pane"
        // state (#5353).  The pane's own ✕ clears this flag, and before it
        // existed there was no way back on: visibility was recomputed from
        // the slice mode, so the pane reopened on the next slice switch or
        // rtty_mark echo.  This is the re-enable, and it mirrors the CW
        // Decode RX/TX toggles above.  MainWindow re-evaluates panel and
        // run state on dialog close via refreshRttyDecodeState().
        auto* rttyDecodeLbl = new QLabel("RTTY Decode:");
        setTone(rttyDecodeLbl, Tone::Caption);
        grid->addWidget(rttyDecodeLbl, 1, 0);
        auto* rttyDecodeBtn = mkTogBtn(
            RttyDecodeSettings::enabled() ? "Enabled" : "Disabled",
            RttyDecodeSettings::enabled());
        rttyDecodeBtn->setObjectName("rttyDecodeEnabled");
        rttyDecodeBtn->setAccessibleName("RTTY Decode");
        rttyDecodeBtn->setAccessibleDescription("Enable or disable the RTTY decoder pane.");
        connect(rttyDecodeBtn, &QPushButton::toggled, this, [rttyDecodeBtn](bool on) {
            RttyDecodeSettings::setEnabled(on);
            rttyDecodeBtn->setText(on ? "Enabled" : "Disabled");
        });
        grid->addWidget(rttyDecodeBtn, 1, 1);

        vbox->addWidget(group);
    }

    vbox->addStretch(1);
    return page;
}
// ── ANAN-100D port: User Out (open collector) matrix ────────────────────────
// Thetis Setup -> OC Control: one row per ham band (no broadcast or VHF rows),
// seven columns OC1..OC7. RX and TX are separate matrices, laid out alike; the
// TX one applies to every kind of transmission (MOX, TUNE, CW -- operator,
// 31.10, no per-pin action). Stored as "AnanOcRx_<band>" / "AnanOcTx_<band>"
// bit masks;
// Hl2Backend's ANAN timer pushes them, P2Transport sets High Priority byte
// 1401 from the band of the receiver (RX) or of the transmitter (TX).
static QGroupBox* buildAnanUserOutGroup(QWidget* owner, bool tx)
{
    auto* group = new QGroupBox(tx ? QStringLiteral("User Out - Transmit")
                                   : QStringLiteral("User Out - Receive"));
    auto* vb = new QVBoxLayout(group);
    vb->setSpacing(6);

    auto* intro = new QLabel(tx
        ? QStringLiteral("Open-collector outputs (OC1..OC7) during any transmission "
                         "(MOX, TUNE, CW), by the band of the transmit frequency. Outside "
                         "the amateur bands all outputs are off.")
        : QStringLiteral("Open-collector outputs (OC1..OC7) while receiving, by the band "
                         "of RX1 (the receiver on ADC1). Outside the amateur bands all "
                         "outputs are off."));
    setTone(intro, Tone::Hint);
    intro->setWordWrap(true);
    vb->addWidget(intro);

    auto* gridHost = new QWidget;
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(3);
    for (int pin = 0; pin < anan::kOcPinCount; ++pin) {
        auto* h = new QLabel(QStringLiteral("OC%1").arg(pin + 1));
        setTone(h, Tone::Heading);
        grid->addWidget(h, 0, pin + 1, Qt::AlignHCenter);
    }
    const QString prefix = tx ? QStringLiteral("AnanOcTx_") : QStringLiteral("AnanOcRx_");
    for (int b = 0; b < anan::kOcBandCount; ++b) {
        const QString band = QLatin1String(anan::kOcBandNames[b]);
        const QString key = prefix + band;
        auto* lbl = new QLabel(band);
        applyLabelStyle(lbl);
        grid->addWidget(lbl, b + 1, 0);
        const int mask = AppSettings::instance().value(key, 0).toInt();
        for (int pin = 0; pin < anan::kOcPinCount; ++pin) {
            auto* cb = new QCheckBox;
            cb->setChecked((mask >> pin) & 1);
            cb->setToolTip(QStringLiteral("%1: OC%2 on while %3")
                               .arg(band).arg(pin + 1)
                               .arg(tx ? QStringLiteral("transmitting") : QStringLiteral("receiving")));
            QObject::connect(cb, &QCheckBox::toggled, owner, [key, pin](bool on) {
                auto& st = AppSettings::instance();
                int m = st.value(key, 0).toInt();
                m = on ? (m | (1 << pin)) : (m & ~(1 << pin));
                st.setValue(key, m & 0x7f);
                st.save();
            });
            grid->addWidget(cb, b + 1, pin + 1, Qt::AlignHCenter);
        }
    }
    grid->setColumnStretch(anan::kOcPinCount + 1, 1);
    vb->addWidget(gridHost);
    return group;
}

// ── ANAN-100D port: TX profiles ─────────────────────────────────────────────
// Client-side named sets of the transmit settings, stored as one JSON object
// in "AnanTxProfiles" ({name: {...}}), the last chosen in "AnanTxProfile".
namespace {
QJsonObject ananTxProfiles()
{
    const QByteArray raw =
        AppSettings::instance().value(QStringLiteral("AnanTxProfiles"), QString()).toString().toUtf8();
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    return doc.isObject() ? doc.object() : QJsonObject();
}

void storeAnanTxProfiles(const QJsonObject& all)
{
    auto& st = AppSettings::instance();
    st.setValue(QStringLiteral("AnanTxProfiles"),
                QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact)));
    st.save();
}

anan::AnanPureSignal* profilePureSignal(RadioModel* model)
{
    if (!model || !model->isConnected())
        return nullptr;
    auto* be = dynamic_cast<hl2::Hl2Backend*>(model->backend());
    return be ? be->pureSignal() : nullptr;
}

// PureSignal settings in a TX profile (operator, 01.11): from the running
// controller, or from AppSettings (AnanPs*) while no radio is connected.
QJsonObject capturePs(RadioModel* model)
{
    QJsonObject o;
    if (auto* ps = profilePureSignal(model)) {
        const auto& s = ps->settings();
        o.insert(QStringLiteral("enabled"), s.enabled);
        o.insert(QStringLiteral("mode"), s.mode == anan::AnanPureSignal::Mode::Single ? 1 : 0);
        o.insert(QStringLiteral("source"), s.feedbackSource);
        o.insert(QStringLiteral("autoAtt"), s.autoAttenuate);
        o.insert(QStringLiteral("att"), s.attDb);
        o.insert(QStringLiteral("hwPeak"), s.hwPeak);
        o.insert(QStringLiteral("autoHwPeak"), s.autoHwPeak);
        o.insert(QStringLiteral("cfgVer"), 2);
        o.insert(QStringLiteral("moxDelay"), s.moxDelaySec);
        o.insert(QStringLiteral("ampDelayNs"), s.ampDelayNs);
        o.insert(QStringLiteral("tt1"), s.ttFreq1);
        o.insert(QStringLiteral("tt2"), s.ttFreq2);
        o.insert(QStringLiteral("ttMag"), s.ttMag);
        return o;
    }
    auto& st = AppSettings::instance();
    auto tf = [&st](const char* k, bool d) {
        return st.value(QLatin1String(k), d ? QStringLiteral("True") : QStringLiteral("False"))
                   .toString() == QLatin1String("True");
    };
    o.insert(QStringLiteral("enabled"), tf("AnanPsEnabled", false));
    o.insert(QStringLiteral("mode"), st.value(QStringLiteral("AnanPsMode"), 0).toInt());
    o.insert(QStringLiteral("source"), st.value(QStringLiteral("AnanPsSource"), 0).toInt());
    o.insert(QStringLiteral("autoAtt"), tf("AnanPsAutoAtt", true));
    o.insert(QStringLiteral("att"), st.value(QStringLiteral("AnanPsAttDb"), 20).toInt());
    o.insert(QStringLiteral("hwPeak"), st.value(QStringLiteral("AnanPsHwPeak"), 0.2899).toDouble());
    o.insert(QStringLiteral("autoHwPeak"), tf("AnanPsAutoHwPeak", false));
    o.insert(QStringLiteral("cfgVer"), 2);
    o.insert(QStringLiteral("moxDelay"), st.value(QStringLiteral("AnanPsMoxDelay"), 0.2).toDouble());
    o.insert(QStringLiteral("ampDelayNs"), st.value(QStringLiteral("AnanPsAmpDelayNs"), 150.0).toDouble());
    o.insert(QStringLiteral("tt1"), st.value(QStringLiteral("AnanPsTtFreq1"), 700.0).toDouble());
    o.insert(QStringLiteral("tt2"), st.value(QStringLiteral("AnanPsTtFreq2"), 1900.0).toDouble());
    o.insert(QStringLiteral("ttMag"), st.value(QStringLiteral("AnanPsTtMag"), 0.49).toDouble());
    return o;
}

void applyPs(RadioModel* model, const QJsonObject& o)
{
    anan::AnanPureSignal::Settings s;
    s.enabled = o.value(QStringLiteral("enabled")).toBool();
    s.mode = o.value(QStringLiteral("mode")).toInt() == 1 ? anan::AnanPureSignal::Mode::Single
                                                           : anan::AnanPureSignal::Mode::Auto;
    s.feedbackSource = std::clamp(o.value(QStringLiteral("source")).toInt(), 0, 2);
    s.autoAttenuate = o.value(QStringLiteral("autoAtt")).toBool(true);
    s.attDb = std::clamp(o.value(QStringLiteral("att")).toInt(20), 0, 31);
    // A profile saved before the CFIR (cfgVer < 2) holds the HW peak measured
    // without it (~0.324): Thetis' 0.2899 instead, automatic follow off.
    const bool v2 = o.value(QStringLiteral("cfgVer")).toInt(1) >= 2;
    s.hwPeak = v2 ? o.value(QStringLiteral("hwPeak")).toDouble(0.2899) : 0.2899;
    s.autoHwPeak = v2 && o.value(QStringLiteral("autoHwPeak")).toBool(false);
    s.moxDelaySec = o.value(QStringLiteral("moxDelay")).toDouble(0.2);
    s.ampDelayNs = o.value(QStringLiteral("ampDelayNs")).toDouble(150.0);
    s.ttFreq1 = o.value(QStringLiteral("tt1")).toDouble(700.0);
    s.ttFreq2 = o.value(QStringLiteral("tt2")).toDouble(1900.0);
    s.ttMag = o.value(QStringLiteral("ttMag")).toDouble(0.49);
    if (auto* ps = profilePureSignal(model)) {
        ps->applySettings(s);
        return;
    }
    auto& st = AppSettings::instance();
    auto tf = [](bool b) { return b ? QStringLiteral("True") : QStringLiteral("False"); };
    st.setValue(QStringLiteral("AnanPsEnabled"), tf(s.enabled));
    st.setValue(QStringLiteral("AnanPsMode"), s.mode == anan::AnanPureSignal::Mode::Single ? 1 : 0);
    st.setValue(QStringLiteral("AnanPsSource"), s.feedbackSource);
    st.setValue(QStringLiteral("AnanPsAutoAtt"), tf(s.autoAttenuate));
    st.setValue(QStringLiteral("AnanPsAttDb"), s.attDb);
    st.setValue(QStringLiteral("AnanPsHwPeak"), s.hwPeak);
    st.setValue(QStringLiteral("AnanPsAutoHwPeak"), tf(s.autoHwPeak));
    st.setValue(QStringLiteral("AnanPsMoxDelay"), s.moxDelaySec);
    st.setValue(QStringLiteral("AnanPsAmpDelayNs"), s.ampDelayNs);
    st.setValue(QStringLiteral("AnanPsTtFreq1"), s.ttFreq1);
    st.setValue(QStringLiteral("AnanPsTtFreq2"), s.ttFreq2);
    st.setValue(QStringLiteral("AnanPsTtMag"), s.ttMag);
    st.save();
}

// Build 407 (operator, 14.11): the microphone profiles of the Mic applet
// (four per group, "MicProfile_<group>_<N>", the last used in
// "MicProfileLast_<group>") are a part of a TX profile: {group: {"1".."4":
// {...}, "last": N}}.
const char* const kMicProfileGroups[] = {"SSB", "AM", "FM", "FDV"};

QJsonObject captureMicProfileSet()
{
    auto& st = AppSettings::instance();
    QJsonObject all;
    for (const char* g : kMicProfileGroups) {
        const QString group = QLatin1String(g);
        QJsonObject o;
        for (int n = 1; n <= 4; ++n) {
            const QJsonObject slot = QJsonDocument::fromJson(
                st.value(QStringLiteral("MicProfile_%1_%2").arg(group).arg(n), QString())
                    .toString().toUtf8()).object();
            if (!slot.isEmpty())
                o.insert(QString::number(n), slot);
        }
        o.insert(QStringLiteral("last"),
                 st.value(QStringLiteral("MicProfileLast_%1").arg(group), 0).toInt());
        all.insert(group, o);
    }
    return all;
}

// The set replaces the stored one as a whole: a slot the TX profile holds
// empty becomes empty. The controls are not touched here -- the TX profile
// carries its own values of them.
void applyMicProfileSet(const QJsonObject& all)
{
    auto& st = AppSettings::instance();
    for (const char* g : kMicProfileGroups) {
        const QString group = QLatin1String(g);
        const QJsonObject o = all.value(group).toObject();
        for (int n = 1; n <= 4; ++n) {
            const QJsonObject slot = o.value(QString::number(n)).toObject();
            st.setValue(QStringLiteral("MicProfile_%1_%2").arg(group).arg(n),
                        slot.isEmpty() ? QString()
                                       : QString::fromUtf8(QJsonDocument(slot).toJson(QJsonDocument::Compact)));
        }
        st.setValue(QStringLiteral("MicProfileLast_%1").arg(group),
                    std::clamp(o.value(QStringLiteral("last")).toInt(), 0, 4));
    }
    st.save();
    const auto widgets = QApplication::allWidgets();
    for (QWidget* w : widgets) {
        if (w->inherits("AetherSDR::PhoneCwApplet"))
            QMetaObject::invokeMethod(w, "micProfilesReloaded", Qt::QueuedConnection);
    }
    qInfo().noquote() << "Mic profiles replaced by the TX profile";
}

QJsonObject captureAnanTxProfile(RadioModel* model)
{
    auto& tx = model->transmitModel();
    auto& eq = model->equalizerModel();
    auto& st = AppSettings::instance();
    QJsonObject p;
    p.insert(QStringLiteral("rfPower"), tx.rfPower());
    p.insert(QStringLiteral("tunePower"), tx.tunePower());
    p.insert(QStringLiteral("micLevel"), tx.micLevel());
    p.insert(QStringLiteral("micSource"), st.value(QStringLiteral("AnanMicSource"), 0).toInt());
    // Build 523 (operator, 19.11): no "micBoost" -- the +20 dB is a device
    // setting ("Mic +20 dB"), not a part of a profile.
    p.insert(QStringLiteral("procOn"), tx.speechProcessorEnable());
    p.insert(QStringLiteral("procLevel"), tx.speechProcessorLevel());
    p.insert(QStringLiteral("txLow"), tx.txFilterLow());
    p.insert(QStringLiteral("txHigh"), tx.txFilterHigh());
    p.insert(QStringLiteral("monLevel"), tx.monGainSb());
    p.insert(QStringLiteral("eqOn"), eq.txEnabled());
    QJsonArray bands;
    for (int b = 0; b < EqualizerModel::BandCount; ++b)
        bands.append(eq.txBand(static_cast<EqualizerModel::Band>(b)));
    p.insert(QStringLiteral("eqBands"), bands);
    p.insert(QStringLiteral("pureSignal"), capturePs(model));
    p.insert(QStringLiteral("micProfiles"), captureMicProfileSet());
    // Build 437: RF Delay, the transmitter's readiness delay (all modes).
    p.insert(QStringLiteral("rfDelayMs"),
             std::clamp(st.value(QStringLiteral("AnanRfDelayMs"), 25).toInt(), 1, 255));
    return p;
}

void applyAnanTxProfile(RadioModel* model, const QJsonObject& p)
{
    auto& tx = model->transmitModel();
    auto& eq = model->equalizerModel();
    auto& st = AppSettings::instance();
    // Settings the applets read back on the next mic-state refresh first.
    if (p.contains(QStringLiteral("micSource")))
        st.setValue(QStringLiteral("AnanMicSource"),
                    std::clamp(p.value(QStringLiteral("micSource")).toInt(), 0, 2));
    // Build 524: the Mic applet keeps a level per microphone -- the
    // profile's level is that of the microphone it selects (before the
    // model is told, so the applet does not bring the older one back).
    if (p.contains(QStringLiteral("micLevel")))
        st.setValue(st.value(QStringLiteral("AnanMicSource"), 0).toInt() == 1
                        ? QStringLiteral("AnanMicLevelCdc") : QStringLiteral("AnanMicLevelPc"),
                    p.value(QStringLiteral("micLevel")).toInt());
    // Build 437: a profile stored before has none -- the present delay stays.
    if (p.contains(QStringLiteral("rfDelayMs")))
        st.setValue(QStringLiteral("AnanRfDelayMs"), std::clamp(p.value(QStringLiteral("rfDelayMs")).toInt(), 1, 255));
    st.save();
    if (p.contains(QStringLiteral("rfPower")))
        tx.setRfPower(p.value(QStringLiteral("rfPower")).toInt());
    if (p.contains(QStringLiteral("tunePower")))
        tx.setTunePower(p.value(QStringLiteral("tunePower")).toInt());
    if (p.contains(QStringLiteral("micLevel")))
        tx.setMicLevel(p.value(QStringLiteral("micLevel")).toInt());
    if (p.contains(QStringLiteral("procOn")))
        tx.setSpeechProcessorEnable(p.value(QStringLiteral("procOn")).toBool());
    if (p.contains(QStringLiteral("procLevel")))
        tx.setSpeechProcessorLevel(p.value(QStringLiteral("procLevel")).toInt());
    if (p.contains(QStringLiteral("txLow")) && p.contains(QStringLiteral("txHigh"))) {
        const int lo = p.value(QStringLiteral("txLow")).toInt();
        const int hi = p.value(QStringLiteral("txHigh")).toInt();
        // Order matters against the min-width rule: widen first.
        if (lo < tx.txFilterLow()) { tx.setTxFilterLow(lo); tx.setTxFilterHigh(hi); }
        else { tx.setTxFilterHigh(hi); tx.setTxFilterLow(lo); }
    }
    if (p.contains(QStringLiteral("monLevel")))
        tx.setMonGainSb(p.value(QStringLiteral("monLevel")).toInt());
    if (p.contains(QStringLiteral("eqBands"))) {
        const QJsonArray bands = p.value(QStringLiteral("eqBands")).toArray();
        for (int b = 0; b < EqualizerModel::BandCount && b < bands.size(); ++b)
            eq.setTxBand(static_cast<EqualizerModel::Band>(b), bands.at(b).toInt());
    }
    if (p.contains(QStringLiteral("eqOn")))
        eq.setTxEnabled(p.value(QStringLiteral("eqOn")).toBool());
    if (p.contains(QStringLiteral("pureSignal")))
        applyPs(model, p.value(QStringLiteral("pureSignal")).toObject());
    // A TX profile stored before build 407 has none: the stored ones stay.
    if (p.value(QStringLiteral("micProfiles")).isObject())
        applyMicProfileSet(p.value(QStringLiteral("micProfiles")).toObject());
}
} // namespace

QWidget* RadioSetupDialog::buildTxTab()
{
    // ANAN-100D port (operator, 31.10): TX profiles and the TX User Out
    // matrix. The Flex timings / interlocks / max power page is gone.
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    {
        auto* group = new QGroupBox("TX Profiles");
        auto* gvb = new QVBoxLayout(group);
        gvb->setSpacing(6);
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel("Profile:");
        applyLabelStyle(lbl);
        row->addWidget(lbl);
        auto* cmb = new QComboBox;
        AetherSDR::applyComboStyle(cmb);
        cmb->setMinimumWidth(180);
        cmb->setAccessibleName(QStringLiteral("TX profile"));
        row->addWidget(cmb);
        auto* saveBtn = new QPushButton("Save");
        saveBtn->setToolTip(QStringLiteral("Store the current transmit settings in the selected profile"));
        auto* saveAsBtn = new QPushButton("Save As...");
        saveAsBtn->setToolTip(QStringLiteral("Store the current transmit settings as a new profile"));
        auto* delBtn = new QPushButton("Delete");
        delBtn->setToolTip(QStringLiteral("Delete the selected profile"));
        row->addWidget(saveBtn);
        row->addWidget(saveAsBtn);
        row->addWidget(delBtn);
        row->addStretch(1);
        gvb->addLayout(row);

        auto* hint = new QLabel(
            "A profile holds: RF power, TUNE power, microphone source (PC / MIC / TEST), "
            "mic gain, PROC on and level, TX filter low/high, monitor level and "
            "the TX equalizer, the PureSignal settings and the microphone profiles of the Mic "
            "applet (Profile 1-4 of SSB, AM, FM and FDV, with AetherTX and the RX / TX "
            "equalizers). Choosing a profile "
            "applies it at once.");
        setTone(hint, Tone::Hint);
        hint->setWordWrap(true);
        gvb->addWidget(hint);

        auto reload = [cmb](const QString& select) {
            const QSignalBlocker b(cmb);
            cmb->clear();
            const QJsonObject all = ananTxProfiles();
            QStringList names = all.keys();
            names.sort(Qt::CaseInsensitive);
            cmb->addItems(names);
            const int i = cmb->findText(select);
            cmb->setCurrentIndex(i >= 0 ? i : (names.isEmpty() ? -1 : 0));
        };
        reload(AppSettings::instance().value(QStringLiteral("AnanTxProfile"), QString()).toString());
        auto syncButtons = [cmb, saveBtn, delBtn] {
            const bool any = cmb->currentIndex() >= 0;
            saveBtn->setEnabled(any);
            delBtn->setEnabled(any);
        };
        syncButtons();

        connect(cmb, &QComboBox::currentTextChanged, this, [this, syncButtons](const QString& name) {
            syncButtons();
            if (name.isEmpty())
                return;
            const QJsonObject all = ananTxProfiles();
            if (!all.contains(name))
                return;
            applyAnanTxProfile(m_model, all.value(name).toObject());
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("AnanTxProfile"), name);
            st.save();
        });
        connect(saveBtn, &QPushButton::clicked, this, [this, cmb] {
            const QString name = cmb->currentText();
            if (name.isEmpty())
                return;
            QJsonObject all = ananTxProfiles();
            all.insert(name, captureAnanTxProfile(m_model));
            storeAnanTxProfiles(all);
        });
        connect(saveAsBtn, &QPushButton::clicked, this, [this, reload, syncButtons] {
            bool ok = false;
            const QString name = QInputDialog::getText(
                this, QStringLiteral("Save TX Profile"), QStringLiteral("Profile name:"),
                QLineEdit::Normal, QString(), &ok).trimmed();
            if (!ok || name.isEmpty())
                return;
            QJsonObject all = ananTxProfiles();
            all.insert(name, captureAnanTxProfile(m_model));
            storeAnanTxProfiles(all);
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("AnanTxProfile"), name);
            st.save();
            reload(name);
            syncButtons();
        });
        connect(delBtn, &QPushButton::clicked, this, [this, cmb, reload, syncButtons] {
            const QString name = cmb->currentText();
            if (name.isEmpty())
                return;
            if (QMessageBox::question(this, QStringLiteral("Delete TX Profile"),
                                      QStringLiteral("Delete profile \"%1\"?").arg(name))
                != QMessageBox::Yes)
                return;
            QJsonObject all = ananTxProfiles();
            all.remove(name);
            storeAnanTxProfiles(all);
            reload(QString());
            syncButtons();
        });
        vbox->addWidget(group);
    }

    // ANAN fork build 631 (operator, 22.11: "in Radio Setup -> Transmit a
    // group TX Panadapter with three boxes: Zoom for CW, Zoom for SSB -- move
    // them here from the applets -- and Zoom for FreeDV"). While transmitting
    // the panadapter zooms onto the transmitted signal; a box off keeps the
    // receive view for that mode (no zoom, no fixed TX scale). Read at each
    // key-down (MainWindow, radioTransmittingChanged).
    {
        // Build 670 (operator, 24.11: "four boxes now -- lay them out in two
        // columns to save room"): a grid, the hint across both columns.
        auto* group = new QGroupBox("TX Panadapter");
        auto* gvb = new QGridLayout(group);
        gvb->setHorizontalSpacing(16);
        gvb->setVerticalSpacing(6);
        int boxIndex = 0;
        auto box = [gvb, &boxIndex](const QString& text, const QString& key, const QString& tip) {
            auto* cb = new QCheckBox(text);
            cb->setToolTip(tip);
            cb->setChecked(AppSettings::instance().value(key, QStringLiteral("True")).toString()
                           == QLatin1String("True"));
            QObject::connect(cb, &QCheckBox::toggled, cb, [key](bool on) {
                auto& st = AppSettings::instance();
                st.setValue(key, on ? QStringLiteral("True") : QStringLiteral("False"));
                st.save();
            });
            gvb->addWidget(cb, boxIndex / 2, boxIndex % 2);
            ++boxIndex;
        };
        // Build 669 (operator, 24.11): "Show TX Panorama when SSB / CW /
        // FreeDV"; off, the receive panadapter stands frozen while
        // transmitting (trace and waterfall). Same settings keys.
        box(QStringLiteral("Show TX Panorama when SSB"), QStringLiteral("AnanTxZoomVoice"),
            QStringLiteral("SSB and every other mode but CW and FreeDV (AM, FM, digital)"));
        box(QStringLiteral("Show TX Panorama when CW"), QStringLiteral("AnanTxZoomCw"),
            QStringLiteral("CW, CWL"));
        box(QStringLiteral("Show TX Panorama when FreeDV"), QStringLiteral("AnanTxZoomFdv"),
            QStringLiteral("FreeDV / RADE on the transmitting receiver"));
        // Build 670 (operator, 24.11: "a box Stop Waterfall when TX: stops the
        // waterfall while transmitting in duplex; on by default").
        box(QStringLiteral("Stop Waterfall when TX"), QStringLiteral("AnanDupStopWaterfall"),
            QStringLiteral("DUP: the waterfall stands still while transmitting (the spectrum stays live)"));
        auto* hint = new QLabel(
            "Show TX Panorama on: while transmitting, the panadapter shows the transmitted signal "
            "(zoomed onto it, TX scale). Off: the receive panadapter stands frozen until the "
            "transmission ends. DUP (TX applet) keeps the receive panadapter live in every mode; "
            "Stop Waterfall when TX stops its waterfall while transmitting.");
        setTone(hint, Tone::Hint);
        hint->setWordWrap(true);
        gvb->addWidget(hint, (boxIndex + 1) / 2, 0, 1, 2);
        vbox->addWidget(group);
    }

    // Build 378 (a user in Russia was refused transmit "by the US rules"):
    // the region whose amateur bands the transmitter is allowed in. It is
    // the band plan of View -> Band Plan, which is where it could only be
    // chosen until now; filled by setBandPlanManager().
    {
        auto* group = new QGroupBox("Transmit band limits");
        auto* gvb = new QVBoxLayout(group);
        gvb->setSpacing(6);
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* lbl = new QLabel("Region (band plan):");
        applyLabelStyle(lbl);
        row->addWidget(lbl);
        m_txRegionCombo = new QComboBox;
        AetherSDR::applyComboStyle(m_txRegionCombo);
        m_txRegionCombo->setMinimumWidth(180);
        m_txRegionCombo->setAccessibleName(QStringLiteral("Transmit region"));
        row->addWidget(m_txRegionCombo);
        row->addStretch(1);
        gvb->addLayout(row);
        auto* hint = new QLabel(
            "The transmitter keys only inside the amateur bands of this band plan (the same plan "
            "the panadapter shows: View -> Band Plan). Choose the plan of your region -- IARU "
            "Region 1 for Europe, Russia and Africa, Region 2 for the Americas, Region 3 for Asia "
            "and the Pacific. Through a transverter the plan is not applied: the transverter set "
            "up on the XVTR page is the limit (and its RX Only switch).");
        setTone(hint, Tone::Hint);
        hint->setWordWrap(true);
        gvb->addWidget(hint);
        vbox->addWidget(group);
        wireTxRegionCombo();
    }

    vbox->addWidget(buildAnanUserOutGroup(this, /*tx=*/true));
    vbox->addStretch(1);
    return page;
}

void RadioSetupDialog::setBandPlanManager(BandPlanManager* manager)
{
    m_bandPlanMgr = manager;
    wireTxRegionCombo();
}

// The pages are built on first use, so either of the two may come first: the
// manager (from MainWindow, right after construction) or the TX page.
void RadioSetupDialog::wireTxRegionCombo()
{
    if (!m_txRegionCombo || !m_bandPlanMgr || m_txRegionCombo->count() > 0)
        return;
    auto* combo = m_txRegionCombo;
    BandPlanManager* const manager = m_bandPlanMgr;
    auto sync = [combo, manager] {
        const QSignalBlocker b(combo);
        if (combo->count() == 0)
            combo->addItems(manager->availablePlans());
        combo->setCurrentIndex(combo->findText(manager->activePlanName()));
    };
    sync();
    // The menu may change it while this window is open, and the other way.
    connect(manager, &BandPlanManager::planChanged, combo, sync);
    connect(combo, &QComboBox::currentTextChanged, manager, [manager](const QString& name) {
        if (!name.isEmpty() && name != manager->activePlanName())
            manager->setActivePlan(name);
    });
}

QWidget* RadioSetupDialog::buildRxTab()
{
    // ANAN-100D port (operator, 31.10): the decoder switches (moved from the
    // removed Phone & CW page) and the RX User Out matrix. The Flex
    // frequency offset / 10 MHz reference groups are gone.
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    {
        auto* group = new QGroupBox("Decoders");
        auto* grid = new QGridLayout(group);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        grid->setColumnStretch(2, 1);
        auto mkTogBtn = [](const QString& text, bool checked) {
            auto* btn = new QPushButton(text);
            btn->setCheckable(true);
            btn->setChecked(checked);
            setButtonRole(btn, ButtonRole::Select);
            return btn;
        };

        // CW Decode -- independent RX / TX toggles (#2417). MainWindow
        // re-evaluates run state on dialog close (refreshCwDecodeState()).
        auto* cwLbl = new QLabel("CW Decode:");
        applyLabelStyle(cwLbl);
        grid->addWidget(cwLbl, 0, 0);
        auto* rxDecodeBtn = mkTogBtn("RX", CwDecodeSettings::rxEnabled());
        auto* txDecodeBtn = mkTogBtn("TX", CwDecodeSettings::txEnabled());
        rxDecodeBtn->setToolTip(QStringLiteral("Decode the received CW signal"));
        txDecodeBtn->setToolTip(QStringLiteral("Decode your own keying"));
        connect(rxDecodeBtn, &QPushButton::toggled, this, [](bool on) {
            CwDecodeSettings::setRxEnabled(on);
        });
        connect(txDecodeBtn, &QPushButton::toggled, this, [](bool on) {
            CwDecodeSettings::setTxEnabled(on);
        });
        auto* cwRow = new QHBoxLayout;
        cwRow->setSpacing(6);
        cwRow->addWidget(rxDecodeBtn);
        cwRow->addWidget(txDecodeBtn);
        grid->addLayout(cwRow, 0, 1);

        // RTTY Decode -- the operator's "I want the decoder pane" state
        // (#5353); the pane's own close button clears it.
        auto* rttyLbl = new QLabel("RTTY Decode:");
        applyLabelStyle(rttyLbl);
        grid->addWidget(rttyLbl, 1, 0);
        auto* rttyBtn = mkTogBtn(RttyDecodeSettings::enabled() ? "Enabled" : "Disabled",
                                 RttyDecodeSettings::enabled());
        rttyBtn->setObjectName("rttyDecodeEnabled");
        rttyBtn->setAccessibleName("RTTY Decode");
        connect(rttyBtn, &QPushButton::toggled, this, [rttyBtn](bool on) {
            RttyDecodeSettings::setEnabled(on);
            rttyBtn->setText(on ? "Enabled" : "Disabled");
        });
        grid->addWidget(rttyBtn, 1, 1, Qt::AlignLeft);

        auto* hint = new QLabel("Changes take effect when this window is closed.");
        setTone(hint, Tone::Hint);
        grid->addWidget(hint, 2, 0, 1, 3);
        vbox->addWidget(group);
    }

    {
        // S-meter reading (operator, 03.11): correction, attenuator and an
        // external LNA, one compact row; applied at once and saved.
        auto& ui = AetherSDR::anan::AnanUiState::instance();
        auto* group = new QGroupBox("S-meter Calibration");
        auto* row = new QHBoxLayout(group);
        row->setSpacing(8);
        auto* corrLbl = new QLabel("Correction:");
        applyLabelStyle(corrLbl);
        auto* corr = new QDoubleSpinBox;
        corr->setObjectName(QStringLiteral("ananSMeterCorr"));
        corr->setRange(-50.0, 50.0);
        corr->setDecimals(1);
        corr->setSingleStep(0.5);
        corr->setSuffix(" dB");
        corr->setValue(ui.sMeterCorrDb);
        corr->setToolTip(QStringLiteral("Added to the S-meter reading (-50..+50 dB)."));
        auto* useAtt = new QCheckBox("ATT");
        useAtt->setChecked(ui.sMeterUseAtt);
        useAtt->setToolTip(QStringLiteral("Add the step attenuator: the reading refers to the antenna."));
        auto* useLna = new QCheckBox("LNA");
        useLna->setChecked(ui.sMeterUseLna);
        useLna->setToolTip(QStringLiteral("Subtract the LNA gain while the LNA is on (panadapter ANT panel)."));
        auto* lna = new QSpinBox;
        lna->setObjectName(QStringLiteral("ananSMeterLnaGain"));
        lna->setRange(0, 99);
        lna->setSuffix(" dB");
        lna->setValue(ui.sMeterLnaGainDb);
        lna->setEnabled(ui.sMeterUseLna);
        lna->setToolTip(QStringLiteral("External LNA gain (0..99 dB)."));
        row->addWidget(corrLbl);
        row->addWidget(corr);
        row->addSpacing(12);
        row->addWidget(useAtt);
        row->addSpacing(12);
        row->addWidget(useLna);
        row->addWidget(lna);
        row->addSpacing(12);
        // Detector: Thetis' "Signal" (peak, its default) or "Sig Avg".
        auto* detLbl = new QLabel("Detector:");
        applyLabelStyle(detLbl);
        auto* det = new QComboBox;
        AetherSDR::applyComboStyle(det);
        det->setObjectName(QStringLiteral("ananSMeterDetector"));
        det->addItem(QStringLiteral("Peak"));
        det->addItem(QStringLiteral("Average"));
        det->setCurrentIndex(ui.sMeterPeak ? 0 : 1);
        det->setToolTip(QStringLiteral(
            "Average (Thetis \"Sig Avg\", default): 100 ms power average (RMS); reads noise\n"
            "lower, follows speech more slowly.\n"
            "Peak (Thetis \"Signal\"): the needle is up as soon as a signal appears.\n"
            "A steady carrier reads the same on both. The numbers on the flag follow\n"
            "this setting too."));
        connect(det, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [](int i) {
            AetherSDR::anan::AnanUiState::instance().setSMeterDetector(i == 0);
        });
        row->addWidget(detLbl);
        row->addWidget(det);
        row->addStretch(1);
        const QPointer<QDoubleSpinBox> corrP(corr);
        const QPointer<QCheckBox> attP(useAtt), lnaOnP(useLna);
        const QPointer<QSpinBox> lnaP(lna);
        auto apply = [corrP, attP, lnaOnP, lnaP] {
            if (!corrP || !attP || !lnaOnP || !lnaP)
                return;
            lnaP->setEnabled(lnaOnP->isChecked());
            AetherSDR::anan::AnanUiState::instance().setSMeter(corrP->value(), attP->isChecked(),
                                                               lnaOnP->isChecked(), lnaP->value());
        };
        connect(corr, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, apply);
        connect(useAtt, &QCheckBox::toggled, this, apply);
        connect(useLna, &QCheckBox::toggled, this, apply);
        connect(lna, QOverload<int>::of(&QSpinBox::valueChanged), this, apply);
        vbox->addWidget(group);
    }

    {
        // Receiver noise floor (operator, 06.11): the panadapter's noise line
        // (dBm / 500 Hz at the ADC) and the receiver's own noise, the base of
        // the AUTO attenuator. It cannot be measured on the air -- on 40 m the
        // antenna noise is far above it even at ATT 31 dB -- so it is captured
        // here with the antenna disconnected (Hl2Backend::ananOwnNoiseCaptureStep).
        auto& ui = AetherSDR::anan::AnanUiState::instance();
        // Build 299: "Signal Noise Floor" -- the noise of the received signal
        // at the ADC input, not the converter's own noise.
        auto* group = new QGroupBox("Signal Noise Floor");
        auto* gv = new QVBoxLayout(group);
        gv->setSpacing(6);
        auto* show = new QCheckBox("Show the signal noise floor at the ADC input");
        show->setObjectName(QStringLiteral("ananShowNoiseLine"));
        show->setChecked(ui.showNoiseLine);
        show->setToolTip(QStringLiteral(
            "Green dashed line: the noise of the received signal at the ADC input, after the\n"
            "attenuator, in dBm / 500 Hz on the S-meter's calibration (the 20th percentile of\n"
            "the spectrum on screen). AUTO ATT and Auto AGC work from it."));
        connect(show, &QCheckBox::toggled, this,
                [](bool on) { AetherSDR::anan::AnanUiState::instance().setShowNoiseLine(on); });
        gv->addWidget(show);
        auto* showAgc = new QCheckBox("Show the AGC gate");
        showAgc->setObjectName(QStringLiteral("ananShowAgcLine"));
        showAgc->setChecked(ui.showAgcLine);
        showAgc->setToolTip(QStringLiteral(
            "Yellow dashed line: the AGC gate as the receiver holds it, in dBm / 500 Hz.\n"
            "Signals above it are levelled by the AGC; below it the gain is fixed.\n"
            "With Auto AGC it is set from the noise floor + NF+ and only shown (marked Auto);\n"
            "set NF+ on its slider. With Auto off, drag it: it is the AGC-T slider."));
        connect(showAgc, &QCheckBox::toggled, this,
                [](bool on) { AetherSDR::anan::AnanUiState::instance().setShowAgcLine(on); });
        gv->addWidget(showAgc);
        auto* ovlTest = new QCheckBox("Test the ADC overload warning on the panadapter");
        ovlTest->setObjectName(QStringLiteral("ananAdcOverloadTest"));
        ovlTest->setChecked(ui.adcOverloadTest);
        ovlTest->setToolTip(QStringLiteral(
            "Shows the blinking \"ADC OVERLOAD\" as if the radio reported clipping (not saved).\n"
            "The radio sends its overload flag in the status packets."));
        connect(ovlTest, &QCheckBox::toggled, this,
                [](bool on) { AetherSDR::anan::AnanUiState::instance().adcOverloadTest = on; });
        gv->addWidget(ovlTest);
        // ANAN fork build 295: the "own noise" capture is gone -- the AUTO
        // attenuator holds an absolute noise floor (ANT panel, NF) and finds
        // the receiver's own noise by itself (Hl2Backend::ananAutoAttStep).
        vbox->addWidget(group);
    }

    vbox->addWidget(buildAnanUserOutGroup(this, /*tx=*/false));
    vbox->addStretch(1);
    return page;
}

// ── Calibration tab ──────────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildCalibrationTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);



    auto* group = new QGroupBox("Frequency Calibration");
    auto* gvb = new QVBoxLayout(group);
    gvb->setSpacing(8);

    auto* grid = new QGridLayout;
    grid->setSpacing(6);
    // Keep the controls next to their labels instead of letting the value
    // column absorb the dialog's full width. Column 3 takes the slack.
    grid->setColumnStretch(0, 0);
    grid->setColumnStretch(1, 0);
    grid->setColumnStretch(2, 0);
    grid->setColumnStretch(3, 1);
    int row = 0;

    // ── Reference ────────────────────────────────────────────────────────────
    auto* refLbl = new QLabel("Reference:");
    applyLabelStyle(refLbl);
    grid->addWidget(refLbl, row, 0);

    auto* refCombo = new QComboBox;
    AetherSDR::applyComboStyle(refCombo);
    // Standards first, then Custom. A bench GPSDO or a signal generator locked
    // to one is the BEST reference available — no ionospheric Doppler (which
    // wanders ~10 ppb at 10 MHz on an HF path), no fading mid-null — so Custom
    // is a first-class entry here, not a fallback.
    refCombo->addItem(QStringLiteral("WWV / WWVH — 10 MHz"), 10'000'000.0);
    refCombo->addItem(QStringLiteral("WWV / WWVH — 5 MHz"), 5'000'000.0);
    refCombo->addItem(QStringLiteral("WWV / WWVH — 15 MHz"), 15'000'000.0);
    refCombo->addItem(QStringLiteral("WWV / WWVH — 20 MHz"), 20'000'000.0);
    refCombo->addItem(QStringLiteral("WWV / WWVH — 25 MHz"), 25'000'000.0);
    refCombo->addItem(QStringLiteral("WWV / WWVH — 2.5 MHz"), 2'500'000.0);
    refCombo->addItem(QStringLiteral("CHU — 7.850 MHz"), 7'850'000.0);
    refCombo->addItem(QStringLiteral("CHU — 3.330 MHz"), 3'330'000.0);
    refCombo->addItem(QStringLiteral("CHU — 14.670 MHz"), 14'670'000.0);
    refCombo->addItem(QStringLiteral("RWM — 4.996 MHz"), 4'996'000.0);    // build 633
    refCombo->addItem(QStringLiteral("RWM — 9.996 MHz"), 9'996'000.0);
    refCombo->addItem(QStringLiteral("RWM — 14.996 MHz"), 14'996'000.0);
    refCombo->addItem(QStringLiteral("GPSDO / signal generator (custom)"), 0.0);
    refCombo->setToolTip(
        QStringLiteral("The true frequency of the signal you are zero-beating.\n"
                       "A local GPSDO is the most accurate choice — attenuate it "
                       "at least 30 dB or couple loosely, its output will overload "
                       "the receiver."));
    refCombo->setMinimumWidth(230);
    grid->addWidget(refCombo, row, 1);

    auto* customEdit = new QLineEdit(QStringLiteral("10.000000"));
    customEdit->setFixedWidth(110);
    customEdit->setValidator(new QDoubleValidator(0.1, 61.44, 6, customEdit));
    customEdit->setToolTip(QStringLiteral("Reference frequency in MHz"));
    customEdit->setVisible(false);
    grid->addWidget(customEdit, row, 2);
    ++row;

    auto referenceHz = [refCombo, customEdit]() -> double {
        const double fixed = refCombo->currentData().toDouble();
        if (fixed > 0.0)
            return fixed;
        // Parse with the same locale the QDoubleValidator accepts. Validating
        // system-locale ("10,000000" on de_DE) and parsing C-locale would let a
        // visibly-valid field read back as 0, and Calibrate would report an
        // empty reference over a field that plainly contains one.
        bool ok = false;
        const double mhz = QLocale::system().toDouble(customEdit->text(), &ok);
        if (!ok)
            return 0.0;
        return mhz * 1.0e6;
    };
    connect(refCombo, &QComboBox::currentIndexChanged, this, [refCombo, customEdit](int) {
        customEdit->setVisible(refCombo->currentData().toDouble() <= 0.0);
    });

    // ── Error, in ppb — the ONE stored number ────────────────────────────────
    auto* ppbLbl = new QLabel("Error:");
    applyLabelStyle(ppbLbl);
    grid->addWidget(ppbLbl, row, 0);

    auto* ppbSpin = new QSpinBox;
    ppbSpin->setObjectName(QStringLiteral("hl2FreqCalPpb"));
    ppbSpin->setRange(Hl2FreqCal::kMinPpb, Hl2FreqCal::kMaxPpb);
    ppbSpin->setSingleStep(10);
    ppbSpin->setSuffix(QStringLiteral(" ppb"));
    ppbSpin->setFixedWidth(120);
    ppbSpin->setAccessibleName(QStringLiteral("Frequency error in parts per billion"));
    ppbSpin->setToolTip(
        QStringLiteral("Positive = the radio's clock runs fast, so signals appear low.\n"
                       "100 ppb is 1 Hz at 10 MHz."));
    ppbSpin->setValue(Hl2FreqCal::loadPpb(m_model->settingsScope()));
    grid->addWidget(ppbSpin, row, 1);

    auto* resetBtn = new QPushButton("Reset");
    resetBtn->setFixedWidth(70);
    resetBtn->setToolTip(QStringLiteral("Return this radio to uncalibrated (0 ppb)"));
    grid->addWidget(resetBtn, row, 2);
    ++row;

    // The single write path for the page: adopt into the backend (which
    // persists, re-pushes every NCO, and moves transmit with them) and refresh
    // the readout. Everything below drives the spinbox; only this applies it.
    auto* readout = new QLabel;
    readout->setObjectName(QStringLiteral("hl2FreqCalReadout"));
    readout->setWordWrap(true);
    setTone(readout, Tone::Value);

    auto activeSliceHz = [this]() -> double {
        for (SliceModel* s : m_model->slices()) {
            if (s && s->isActive())
                return s->frequency() * 1.0e6;   // SliceModel carries MHz
        }
        return 0.0;
    };

    auto refreshReadout = [readout, ppbSpin, activeSliceHz] {
        const int ppb = ppbSpin->value();
        const double clock = Hl2FreqCal::effectiveClockHz(ppb, Hl2FreqCal::kAnanClockHz);
        QString text = QStringLiteral("Effective clock %1 Hz  ·  %2 ppb (%3 ppm)")
            .arg(QLocale::system().toString(qRound64(clock)))
            .arg(ppb)
            .arg(ppb / 1000.0, 0, 'f', 3);
        // The line that makes ppb mean something. "-182 ppb" is abstract;
        // "-5.2 Hz at 28.500 MHz" is the error the operator was looking at.
        if (const double rf = activeSliceHz(); rf > 0.0) {
            text += QStringLiteral("\nWithout this correction, %1 MHz would be off by %2 Hz.")
                .arg(rf / 1.0e6, 0, 'f', 6)
                .arg(Hl2FreqCal::errorHzAt(rf, ppb), 0, 'f', 2);
        }
        readout->setText(text);
    };

    // persist=false applies live without writing the settings store — used by
    // the auto-repeating Trim buttons, which commit once on release.
    //
    // WITH A REQUEST ID, NOT ZERO. The backend refuses a non-zero correction
    // under a locked CL1 reference and states why — through extensionError,
    // which it emits only for a caller that gave it an id. This page used to
    // write with id 0, so the refusal went nowhere and the spin box went on
    // showing a correction the radio had never taken (@on8st, #5923 review).
    // The controls are disabled under CL1 now, so this is the second line of
    // defence rather than the first: it is what still covers CL1 being switched
    // on by the bridge while this page is open, which no reseed has seen yet.
    //
    // refreshReadout() runs BEFORE the write, so the refusal handler below is
    // free to have the last word on the label whether the reply is synchronous
    // (it is today) or not.
    auto apply = [this, ppbSpin, readout, refreshReadout](int ppb, bool persist = true) {
        QSignalBlocker blocker(ppbSpin);
        ppbSpin->setValue(Hl2FreqCal::clampPpb(ppb));
        refreshReadout();
        // ARMED ONLY WHERE AN ANSWER IS GUARANTEED. Hl2Backend replies to every
        // non-zero request id — result or error — on every path including its
        // unknown-verb fallback, so the guard below is always reclaimed. A
        // backend that made no such promise would leak one small QObject per
        // trim tick, so the id stays 0 for anything that does not declare the
        // namespace, which is exactly the behaviour this page had before.
        constexpr quint64 kCalSetRequestIdBase = 0x0500000000000000ull;
        static quint64 nextCalSetId = kCalSetRequestIdBase;
        IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
        const bool canAnswer =
            backend && m_model->backendDeclaresExtension(QStringLiteral("hl2"));
        const quint64 requestId = canAnswer ? nextCalSetId++ : 0;
        if (canAnswer) {
            auto* guard = new QObject(this);
            connect(backend, &IRadioBackend::extensionResult, guard,
                    [guard, requestId](quint64 id, const QVariant&) {
                if (id == requestId) {
                    guard->deleteLater();
                }
            });
            connect(backend, &IRadioBackend::extensionError, guard,
                    [this, guard, requestId, readout](quint64 id, const QString& reason) {
                if (id != requestId) {
                    return;
                }
                guard->deleteLater();
                // Nothing was applied and nothing was stored. Put the radio's
                // own number back — the reseed also re-reads whether the
                // reference is locked, so the controls end up dimmed with the
                // reason on the spin box — and then say why, because a value
                // that quietly reverts is the "reports success while nothing
                // persists" failure this page's own note warns about.
                if (m_calibrationReseed) {
                    m_calibrationReseed();
                }
                readout->setText(readout->text() + QStringLiteral("\n") + reason);
            });
        }
        // The backend owns clamping, persistence and the re-push. Going through
        // it rather than writing settings here is what keeps a mid-session
        // change audible immediately instead of at the next tune.
        m_model->invokeBackendExtension(QStringLiteral("hl2"),
                                        persist ? QStringLiteral("freqcal.set")
                                                : QStringLiteral("freqcal.set_live"),
                                        requestId, QVariant(ppbSpin->value()));
    };

    // Commit on editing-finished rather than on every intermediate keystroke:
    // with keyboard tracking on, typing "-1782" would persist four partial
    // values and command four intermediate frequencies to the radio.
    ppbSpin->setKeyboardTracking(false);
    connect(ppbSpin, &QSpinBox::valueChanged, this, [apply](int v) { apply(v); });
    connect(resetBtn, &QPushButton::clicked, this, [apply] { apply(0); });

    // ── Trim ─────────────────────────────────────────────────────────────────
    //
    // Steps are labelled in Hz-at-10-MHz because that is the unit an operator
    // nulling a beat note is actually hearing. The STORED value stays ppb: the
    // error is fractional, so a step that means 1 Hz on 10 MHz means 0.1 Hz on
    // 160 m, and storing Hz would be right on exactly one band.
    auto* trimLbl = new QLabel("Trim:");
    applyLabelStyle(trimLbl);
    grid->addWidget(trimLbl, row, 0);

    auto* trimRow = new QWidget;
    auto* trimBox = new QHBoxLayout(trimRow);
    trimBox->setContentsMargins(0, 0, 0, 0);
    trimBox->setSpacing(6);

    auto* stepCombo = new QComboBox;
    AetherSDR::applyComboStyle(stepCombo);
    stepCombo->addItem(QStringLiteral("0.1 Hz @ 10 MHz"), 10);
    stepCombo->addItem(QStringLiteral("1 Hz @ 10 MHz"), 100);
    stepCombo->addItem(QStringLiteral("10 Hz @ 10 MHz"), 1000);
    stepCombo->setCurrentIndex(1);

    auto* downBtn = new QPushButton(QStringLiteral("−"));
    auto* upBtn = new QPushButton(QStringLiteral("+"));
    for (QPushButton* b : {downBtn, upBtn}) {
        b->setFixedWidth(44);
        b->setAutoRepeat(true);
        b->setAutoRepeatDelay(400);
        b->setAutoRepeatInterval(120);
    }
    downBtn->setAccessibleName(QStringLiteral("Decrease frequency calibration"));
    upBtn->setAccessibleName(QStringLiteral("Increase frequency calibration"));
    trimBox->addWidget(downBtn);
    trimBox->addWidget(upBtn);
    trimBox->addWidget(stepCombo);
    trimBox->addStretch(1);
    grid->addWidget(trimRow, row, 1, 1, 2);
    ++row;

    // Applied live while held, persisted once on release. Read isDown() inside
    // clicked(), not released(): Qt auto-repeat emits released/clicked/pressed
    // every tick with the button still down, and released() precedes the step,
    // so committing there persists ~8x/s with a stale value
    // (tests/hl2_trim_autorepeat_test.cpp, Qt 6.11).
    auto trim = [apply, ppbSpin, stepCombo](QPushButton* b, int sign) {
        apply(ppbSpin->value() + sign * stepCombo->currentData().toInt(),
              /*persist=*/!b->isDown());
    };
    connect(downBtn, &QPushButton::clicked, this, [trim, downBtn] { trim(downBtn, -1); });
    connect(upBtn, &QPushButton::clicked, this, [trim, upBtn] { trim(upBtn, +1); });

    gvb->addLayout(grid);

    // ── Calibrate ────────────────────────────────────────────────────────────
    // ANAN fork build 633 (operator, 22.11: "I just want to pick a frequency
    // from the list and press Calibrate", as MicronSDR): the active slice goes
    // to the reference, the backend measures the carrier in the receiver's IQ
    // and checks the result with a second capture ("freqcal.measure"), then
    // the slice comes back.
    auto* calRow = new QHBoxLayout;
    calRow->setSpacing(8);
    auto* calBtn = new QPushButton("Calibrate");
    calBtn->setObjectName(QStringLiteral("hl2FreqCalCapture"));
    calBtn->setToolTip(QStringLiteral("Tunes to the reference, measures its carrier and stores the correction."));
    auto* calStatus = new QLabel;
    calStatus->setWordWrap(true);
    calRow->addWidget(calBtn);
    calRow->addWidget(calStatus, 1);
    gvb->addLayout(calRow);

    auto setStatus = [calStatus](const QString& text, Tone tone) {
        calStatus->setText(text);
        setTone(calStatus, tone);
    };

    connect(calBtn, &QPushButton::clicked, this,
            [this, referenceHz, setStatus, calBtn, refCombo, customEdit, ppbSpin, resetBtn] {
        const double ref = referenceHz();
        if (!(ref > 0.0)) {
            setStatus(QStringLiteral("Enter a reference frequency."), Tone::Warn);
            return;
        }
        IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
        if (!backend || !m_model->backendDeclaresExtension(QStringLiteral("hl2"))) {
            setStatus(QStringLiteral("Connect the radio first."), Tone::Warn);
            return;
        }
        SliceModel* slice = nullptr;
        for (SliceModel* s : m_model->slices()) {
            if (s && s->isActive()) {
                slice = s;
                break;
            }
        }
        if (!slice) {
            setStatus(QStringLiteral("No receiver to tune."), Tone::Warn);
            return;
        }
        const QList<QPointer<QWidget>> busy{calBtn, refCombo, customEdit, ppbSpin, resetBtn};
        for (const QPointer<QWidget>& w : busy) {
            if (w)
                w->setEnabled(false);
        }
        setStatus(QStringLiteral("Measuring %1 MHz…").arg(ref / 1.0e6, 0, 'f', 6), Tone::Value);
        QPointer<SliceModel> sp(slice);
        const double oldMhz = slice->frequency();
        const bool retune = std::abs(oldMhz * 1.0e6 - ref) >= 1.0;
        if (retune)
            slice->setFrequency(ref / 1.0e6);
        QTimer::singleShot(retune ? 700 : 0, this, [this, ref, sp, oldMhz, retune, setStatus] {
            IRadioBackend* be = m_model ? m_model->backend() : nullptr;
            auto done = [this, sp, oldMhz, retune] {
                if (retune && sp)
                    sp->setFrequency(oldMhz);
                if (m_calibrationReseed)
                    m_calibrationReseed();   // the stored value, and the controls back on
            };
            if (!be) {
                done();
                setStatus(QStringLiteral("The radio went away."), Tone::Error);
                return;
            }
            constexpr quint64 kCalMeasureIdBase = 0x0600000000000000ull;
            static quint64 nextMeasureId = kCalMeasureIdBase;
            const quint64 requestId = nextMeasureId++;
            auto* guard = new QObject(this);
            connect(be, &IRadioBackend::extensionResult, guard,
                    [guard, requestId, done, setStatus](quint64 id, const QVariant& result) {
                if (id != requestId)
                    return;
                guard->deleteLater();
                done();
                const QVariantMap m = result.toMap();
                setStatus(QStringLiteral("Calibrated on %1 MHz: it was %2 Hz off; correction %3 ppb "
                                         "(was %4). Carrier %5 dBFS, %6 dB above the noise; "
                                         "check passed.")
                              .arg(m.value(QStringLiteral("refHz")).toDouble() / 1.0e6, 0, 'f', 6)
                              .arg(m.value(QStringLiteral("errorHz")).toDouble(), 0, 'f', 2)
                              .arg(m.value(QStringLiteral("ppb")).toInt())
                              .arg(m.value(QStringLiteral("oldPpb")).toInt())
                              .arg(m.value(QStringLiteral("levelDb")).toDouble(), 0, 'f', 1)
                              .arg(m.value(QStringLiteral("snrDb")).toDouble(), 0, 'f', 1),
                          Tone::Ok);
            });
            connect(be, &IRadioBackend::extensionError, guard,
                    [guard, requestId, done, setStatus](quint64 id, const QString& reason) {
                if (id != requestId)
                    return;
                guard->deleteLater();
                done();
                setStatus(QStringLiteral("Not calibrated: %1").arg(reason), Tone::Error);
            });
            m_model->invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("freqcal.measure"),
                                            requestId,
                                            QVariant(QVariantMap{{QStringLiteral("refHz"), ref}}));
        });
    });

    gvb->addWidget(readout);
    vbox->addWidget(group);

    // Keep the "off by N Hz at this frequency" line honest as the operator
    // tunes around looking for the reference.
    auto trackSlice = [this, refreshReadout](SliceModel* s) {
        if (s)
            connect(s, &SliceModel::frequencyChanged, this,
                    [refreshReadout] { refreshReadout(); });
    };
    for (SliceModel* s : m_model->slices())
        trackSlice(s);
    // Slices created after the page was built (including every slice, when the
    // page was built before connecting) would otherwise never move the "off by
    // N Hz" line — the one line that gives this page its reason to exist.
    connect(m_model, &RadioModel::sliceAdded, this,
            [trackSlice, refreshReadout](SliceModel* s) {
        trackSlice(s);
        refreshReadout();
    });

    // Re-seed from the store, and re-check that there is a radio to store
    // against, whenever the dialog is shown or the connected radio changes. The
    // page is built once per process and the dialog is a persistent singleton,
    // so without this the spinbox would keep the value it read at first build —
    // and the next Trim press would commit that number to whichever radio is
    // connected now.
    QPointer<QSpinBox> spinGuard(ppbSpin);
    const QList<QPointer<QWidget>> calControls{
        refCombo, customEdit, ppbSpin, resetBtn, downBtn, upBtn, stepCombo, calBtn};
    // Ask the backend whether this radio is on an external reference, and fold
    // the answer into m_hl2ExternalRefLocked. THROUGH THE SEAM, not through the
    // vendor header: the extension reply is the only thing this file may read,
    // the same rule the HL2 Hardware page follows (EB3, see its note).
    //
    // Synchronous in practice — freqcal.get completes inside the backend and
    // emits its reply before invokeBackendExtension() returns, which is why the
    // handler is armed first and why the caller can read the member on the next
    // line. If that ever stops being true the page is one reseed stale rather
    // than wrong, and the live writer below still corrects it.
    auto askExternalReference = [this, spinGuard] {
        IRadioBackend* backend = m_model ? m_model->backend() : nullptr;
        if (!backend || !m_model->backendDeclaresExtension(QStringLiteral("hl2"))) {
            return;
        }
        constexpr quint64 kCalRequestIdBase = 0x0400000000000000ull;
        static quint64 nextCalId = kCalRequestIdBase;
        const quint64 requestId = nextCalId++;
        auto* guard = new QObject(this);
        connect(backend, &IRadioBackend::extensionResult, guard,
                [this, guard, requestId, spinGuard](quint64 id, const QVariant& result) {
            if (id != requestId) {
                return;
            }
            guard->deleteLater();
            const QVariantMap m = result.toMap();
            // ANAN fork build 634 (operator, 22.11: "calibrated on 10 MHz, but
            // Error stayed at 0, and the readout did not change"): the page
            // read the store of RadioModel's scope (family "anan"), while the
            // backend stores under "hl2" -- so it always read 0. The backend's
            // live correction is the truth; it is shown.
            if (spinGuard && m.contains(QStringLiteral("ppb"))) {
                QSignalBlocker blocker(spinGuard);
                spinGuard->setValue(m.value(QStringLiteral("ppb")).toInt());
            }
            if (m.contains(QStringLiteral("externalReference"))) {
                m_hl2ExternalRefLocked =
                    m.value(QStringLiteral("externalReference")).toBool();
            }
        });
        connect(backend, &IRadioBackend::extensionError, guard,
                [guard, requestId](quint64 id, const QString&) {
            if (id == requestId) {
                guard->deleteLater();   // leave the page as it stands
            }
        });
        m_model->invokeBackendExtension(QStringLiteral("hl2"),
                                        QStringLiteral("freqcal.get"), requestId);
    };

    m_calibrationReseed = [this, spinGuard, calControls, refreshReadout,
                           askExternalReference] {
        if (!spinGuard)
            return;
        {
            QSignalBlocker blocker(spinGuard);
            spinGuard->setValue(Hl2FreqCal::loadPpb(m_model->settingsScope()));
        }
        // No identity, no write — the backend and the bridge verb both refuse in
        // this state, so leaving the controls live would be a UI that reports
        // success while nothing persists.
        const bool haveRadio = !m_model->settingsScope().radioId().isEmpty();
        // AND NOT WHILE THE RADIO IS LOCKED TO CL1. A disciplined 10 MHz
        // reference has already removed the crystal error this page exists to
        // model, so a manual ppb on top of it does not refine the correction —
        // it reintroduces exactly the error that was measured off the old
        // crystal. docs/architecture/hl2-frequency-calibration.md §4 requires
        // the control to be disabled, and the backend refuses the verb as well;
        // this is the half the operator can see.
        //
        // THIS PAGE ASKS FOR ITSELF. It used to read m_hl2ExternalRefLocked and
        // nothing else, and that member has only two writers — both on the HL2
        // Hardware page. Pages are built lazily (addPage() defers every builder
        // but Radio's into m_deferredBuilders), so with CL1 persisted from an
        // earlier session an operator who opens Radio Setup and goes straight to
        // Calibration found every control here ENABLED, and moving one sent
        // freqcal.set with requestId 0 — a request the backend correctly refuses
        // and whose refusal, emitted only `if (requestId != 0)`, went nowhere.
        // The spin box then showed a correction that was never applied or
        // stored, until the next showEvent() put 0 back. This file already names
        // that shape as the thing to avoid: "a UI that reports success while
        // nothing persists" (#5923 review, @on8st).
        //
        // freqcal.get reports externalReference for exactly this reason — its
        // own comment says the answer carries "the reason it is refused in the
        // same answer as the value" — so the page reads it here and stops
        // depending on which page the operator happened to visit first. The
        // member stays as the LIVE path: the HL2 Hardware page's checkbox
        // updates it directly so a mid-session toggle is reflected without a
        // round trip, and this reseed reconciles it on every open.
        askExternalReference();
        const bool locked = m_hl2ExternalRefLocked;
        for (const QPointer<QWidget>& w : calControls) {
            if (w) {
                w->setEnabled(haveRadio && !locked);
            }
        }
        if (spinGuard) {
            spinGuard->setAccessibleDescription(
                locked ? QStringLiteral(
                             "Unavailable: this radio is locked to an external 10 MHz "
                             "reference at CL1, which already removes the crystal's error.")
                       : QString());
            spinGuard->setToolTip(
                locked ? QStringLiteral(
                             "Disabled while the HL2 Hardware page has this radio locked to "
                             "an external 10 MHz reference at CL1 — the reference already "
                             "removes the crystal's error, so a manual correction would "
                             "reintroduce it.")
                       : QString());
        }
        refreshReadout();
    };
    m_calibrationReseed();

    vbox->addStretch(1);
    return page;
}

// ANAN audio tab (unused: the codec volume is in the title bar and the
// microphone choice in the Mic/CW applet).
QWidget* RadioSetupDialog::buildAnanAudioTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);
    auto& st = AppSettings::instance();

    // The codec's volume and mute live in the title bar (the "PC Audio" /
    // "Codec" pill switches the volume control there).

    // ── Microphone ───────────────────────────────────────────────────────────
    auto* micGroup = new QGroupBox("Microphone for transmit");
    auto* mvb = new QVBoxLayout(micGroup);
    auto* micRow = new QHBoxLayout;
    auto* micLbl = new QLabel("Source:");
    applyLabelStyle(micLbl);
    auto* micCombo = new QComboBox;
    micCombo->setObjectName(QStringLiteral("ananMicSource"));
    AetherSDR::applyComboStyle(micCombo);
    micCombo->addItem("Computer microphone");
    micCombo->addItem("Radio codec microphone (CDC)");
    micCombo->setCurrentIndex(st.value(QStringLiteral("AnanMicSource"), 0).toInt() == 1 ? 1 : 0);
    connect(micCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [](int i) {
        AppSettings::instance().setValue(QStringLiteral("AnanMicSource"), i == 1 ? 1 : 0);
        AppSettings::instance().save();
    });
    micRow->addWidget(micLbl);
    micRow->addWidget(micCombo, 1);
    mvb->addLayout(micRow);
    auto* boost = new QCheckBox("Radio mic boost +20 dB");
    boost->setObjectName(QStringLiteral("ananMicBoost"));
    boost->setChecked(st.value(QStringLiteral("AnanMicBoost"), QStringLiteral("True")).toString()
                      == QLatin1String("True"));
    connect(boost, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::instance().setValue(QStringLiteral("AnanMicBoost"),
                                         on ? QStringLiteral("True") : QStringLiteral("False"));
        AppSettings::instance().save();
        // Build 522: the same setting on the ANAN Hardware page.
        if (auto* other = findChild<QCheckBox*>(QStringLiteral("ananHwMicBoost"))) {
            const QSignalBlocker b(other);
            other->setChecked(on);
        }
    });
    mvb->addWidget(boost);
    auto* micHint = new QLabel(
        "The PTT button on the radio's microphone always keys the transmitter. With "
        "\"Radio microphone jack\" the speech comes from that microphone, timed by the "
        "radio itself -- no computer sound card is needed. The mic gain control still "
        "applies.");
    setTone(micHint, Tone::Hint);
    micHint->setWordWrap(true);
    mvb->addWidget(micHint);
    vbox->addWidget(micGroup);
    vbox->addStretch(1);
    return page;
}

QWidget* RadioSetupDialog::buildHl2HardwareTab()
{
    // ANAN-100D port: the ADC options of the ANAN (the page used to describe
    // Hermes-Lite 2 board variants: codec, filter board, CL1 clock, ATU — all
    // removed with HL2 support). Read and written through the backend's
    // hw.get / hw.set extension, stored against the radio's identity.
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    auto controls = std::make_shared<QVector<QPointer<QWidget>>>();

    // Sends only the fields the caller names: hw.set is deliberately partial.
    auto apply = [this](const QVariantMap& fields) {
        m_model->invokeBackendExtension(QStringLiteral("hl2"),
                                        QStringLiteral("hw.set"), 0, fields);
    };

    auto* noRadioLbl = new QLabel(
        "Connect the radio first. These settings describe one physical radio and are "
        "stored against its identity, which does not exist until it has been connected.");
    setTone(noRadioLbl, Tone::Error);
    noRadioLbl->setWordWrap(true);
    noRadioLbl->setVisible(false);
    vbox->addWidget(noRadioLbl);

    // Build 439 (operator, 15.11): Dither / Random moved to the receivers'
    // ANT menus, per ADC (SpectrumOverlayMenu; keys AnanAdc1Dither ...).

    // ANAN-100D port: which radio this board is (Thetis "Radio Model"). One
    // board id covers several models (the 7000DLE, 8000DLE, Orion MkII and
    // Anvelina Pro3 share the Orion II board; the G2 and G2-1K the Saturn),
    // and the model decides the power meter, the volts / current readout and
    // the connector options below. The page is named after it.
    auto* modelGroup = new QGroupBox("Model");
    auto* mvb = new QVBoxLayout(modelGroup);
    mvb->setSpacing(6);
    auto* modelRow = new QHBoxLayout;
    auto* modelLbl = new QLabel("Radio model");
    auto* modelCombo = new QComboBox;
    AetherSDR::applyComboStyle(modelCombo);
    modelCombo->setObjectName(QStringLiteral("ananHwModel"));
    modelCombo->setAccessibleName(QStringLiteral("Radio model"));
    modelCombo->setToolTip(QStringLiteral(
        "The radio type, as the radio reports it. To choose another type,\n"
        "turn on \"Forcedly assign the radio\"."));
    modelCombo->setMinimumWidth(160);
    modelRow->addWidget(modelLbl);
    modelRow->addWidget(modelCombo);
    // Build 267 (operator, 11.11; replaces build 245's "Forced RXx Filter
    // control like 7000", which a radio reporting itself as Hermes never
    // showed): the operator names the radio type. Off: the combo is locked to
    // the reported type. On (after a warning): any type the connection's
    // protocol drives; the session runs with that type's board profile from
    // the next connection.
    auto* forceModelChk = new QCheckBox(QStringLiteral("Forcedly assign the radio"));
    forceModelChk->setObjectName(QStringLiteral("ananHwForceModel"));
    forceModelChk->setToolTip(QStringLiteral(
        "Drive the radio as the type chosen on the left instead of the type it reports\n"
        "(for example a radio with modified firmware that reports the wrong board).\n"
        "Takes effect on the next connection. Choosing the wrong type can limit the\n"
        "radio's functions or damage it."));
    modelRow->addSpacing(12);
    modelRow->addWidget(forceModelChk);
    controls->append(forceModelChk);
    modelRow->addStretch(1);
    mvb->addLayout(modelRow);
    auto* forceNote = new QLabel;
    setTone(forceNote, Tone::Hint);
    forceNote->setWordWrap(true);
    forceNote->setVisible(false);
    mvb->addWidget(forceNote);
    auto* psNote = new QLabel(
        "PureSignal is not available on this radio: its receivers use the DDCs "
        "PureSignal needs.");
    setTone(psNote, Tone::Hint);
    psNote->setWordWrap(true);
    psNote->setVisible(false);
    mvb->addWidget(psNote);
    controls->append(modelCombo);

    // Microphone jack and receive input options (Thetis Setup > General >
    // Hardware Config, "Orion" mic panel; Saturn mic input; "BPF2 Gnd on TX").
    auto* connGroup = new QGroupBox("Microphone && Connectors");
    auto* cvb = new QVBoxLayout(connGroup);
    cvb->setSpacing(6);
    // Build 524 (operator, 19.11): two columns. The first has what an
    // ANAN-100D has; the second starts with "Mic +20 dB", and the options of
    // the bigger radios (mic jack wiring, bias, XLR) appear under it.
    auto* connCols = new QHBoxLayout;
    connCols->setSpacing(24);
    auto* connCol1 = new QVBoxLayout;
    connCol1->setSpacing(6);
    auto* connCol2 = new QVBoxLayout;
    connCol2->setSpacing(6);
    // Build 542 (operator, 20.11): a third column -- what protects the RX2
    // input on transmit.
    auto* connCol3 = new QVBoxLayout;
    connCol3->setSpacing(6);
    connCols->addLayout(connCol1);
    connCols->addLayout(connCol2);
    connCols->addLayout(connCol3);
    connCols->addStretch(1);
    cvb->addLayout(connCols);
    auto mkChk = [&](QVBoxLayout* col, const char* text, const char* name, const char* tip) {
        auto* c = new QCheckBox(QString::fromLatin1(text));
        c->setObjectName(QString::fromLatin1(name));
        c->setToolTip(QString::fromLatin1(tip));
        col->addWidget(c);
        controls->append(c);
        return c;
    };
    // Build 522 (operator, 19.11): "Mic +20 dB", on by default -- what the
    // 20dB button of the P/CW applet did (that button is gone). An
    // application setting ("AnanMicBoost"), so it is not one of `controls`.
    // Build 524: the top of the second column.
    {
        auto* micBoostChk = new QCheckBox(QStringLiteral("Mic +20 dB"));
        micBoostChk->setObjectName(QStringLiteral("ananHwMicBoost"));
        micBoostChk->setToolTip(QStringLiteral(
            "+20 dB boost of the radio's microphone input (CDC)."));
        micBoostChk->setChecked(AppSettings::instance()
                                    .value(QStringLiteral("AnanMicBoost"), QStringLiteral("True"))
                                    .toString() == QLatin1String("True"));
        connect(micBoostChk, &QCheckBox::toggled, this, [this](bool on) {
            AppSettings::instance().setValue(QStringLiteral("AnanMicBoost"),
                                             on ? QStringLiteral("True") : QStringLiteral("False"));
            AppSettings::instance().save();
            if (auto* other = findChild<QCheckBox*>(QStringLiteral("ananMicBoost"))) {
                const QSignalBlocker b(other);
                other->setChecked(on);
            }
        });
        connCol2->addWidget(micBoostChk);
    }
    auto* micPttChk = mkChk(connCol2, "Mic PTT", "ananHwMicPtt",
        "The PTT line of the front-panel microphone jack keys the radio.");
    auto* micTipChk = mkChk(connCol2, "PTT on tip", "ananHwMicTipPtt",   // build 542: short
        "Off (default): microphone and bias on the tip, PTT on the ring.\n"
        "On: PTT on the tip, microphone and bias on the ring.");
    auto* micBiasChk = mkChk(connCol2, "Mic bias", "ananHwMicBias",
        "Bias voltage for an electret microphone.");
    auto* micXlrChk = mkChk(connCol2, "Balanced XLR microphone input", "ananHwMicXlr",
        "ANAN-G2: the balanced XLR input instead of the 3.5 mm jack.");
    // ANAN fork build 1208 (operator, 29.12: a user -- Thetis Setup > Audio >
    // Options "Disable rear speaker jacks audio amplifier"). Shown only where
    // the radio has it: Protocol 2, 7000DLE / 8000DLE / G2 boards.
    auto* spkAmpChk = mkChk(connCol2, "Disable audio amplifier", "ananHwSpkAmpOff",
        "Switches the radio's audio amplifier (the rear speaker jacks) off.");
    // Build 542 (operator, 20.11): both on by default; switching either off
    // asks first -- without them the RX2 input can be damaged on transmit.
    // Build 561 (operator, 21.11): the same for RX1, above it.
    auto* fullAtt1Chk = mkChk(connCol3, "Full ATT RX1 when TX", "ananHwAdc1FullAtt",
        "The first ADC's step attenuator (RX1) at 31 dB while transmitting.\n"
        "Off: it keeps its receive value on transmit.\n"
        "Not applied while PureSignal takes its feedback on that ADC.");
    auto* fullAttChk = mkChk(connCol3, "Full ATT RX2 when TX", "ananHwAdc2FullAtt",
        "The second ADC's step attenuator (RX2) at 31 dB while transmitting.\n"
        "Off: it keeps its receive value on transmit.\n"
        "Not applied while PureSignal takes its feedback on that ADC.");
    auto* gndChk = mkChk(connCol3, "Ground RX2 When TX", "ananHwAdc2Gnd",
        "Grounds the second ADC's input (RX2 / BPF2) while transmitting --\n"
        "the relay of the 7000DLE / 8000DLE / G2 series.\n"
        "Not applied while PureSignal takes its feedback on that ADC.");
    // Build 502 (operator, 18.11): what switches on transmit with PureSignal
    // off (with it on, both always do).
    auto* txBypassChk = mkChk(connCol1, "Bypass BPF1 When TX", "ananHwTxBypassBpf",
        "Bypass the first receiver's band-pass filter (BPF1) on every transmission.\n"
        "Off: only while PureSignal is on. For the 7000DLE / 8000DLE / G2;\n"
        "other radios are sent the protocol's bypass bit all the same.");
    // Build 506.
    auto* txBypass2Chk = mkChk(connCol1, "Bypass BPF2 When TX", "ananHwTxBypassBpf2",
        "Bypass the second receiver's band-pass filter (BPF2) on every transmission.\n"
        "Off: only while PureSignal takes its feedback on ADC2.\n"
        "For the 7000DLE / 8000DLE / G2 (radios with a second filter bank).");
    auto* psCouplerChk = mkChk(connCol1, "PS Coupler Always when TX", "ananHwPsCouplerOnTx",
        "Switch the PureSignal feedback path (the coupler, or the input chosen\n"
        "in the PureSignal applet) on every transmission -- to watch the own\n"
        "signal with PureSignal off. On the 7000DLE / 8000DLE / G2 the receive\n"
        "band-pass filter is bypassed with it. Off: only while PureSignal is on.");
    // ANAN fork build 881 (operator, 28.11: Thetis' "Auto Mute RX2 on TX"
    // and "Auto Mute RX1 on VFO B TX" -- for our receivers A ... D, A as
    // Thetis' RX1 and B ... D as its RX2; build 882: named A-D, the sub
    // receivers A' / B' follow A / B). Application settings, read at
    // each key-down (Hl2Backend::ananRxAudibleOnTx), so not `controls`; both
    // on by default. The transmitting VFO's receiver is always muted.
    {
        auto mkAppChk = [this, connCol3](const QString& text, const QString& key, const QString& tip) {
            auto* c = new QCheckBox(text);
            c->setObjectName(key);
            c->setToolTip(tip);
            c->setChecked(AppSettings::instance().value(key, QStringLiteral("True")).toString()
                          == QLatin1String("True"));
            connect(c, &QCheckBox::toggled, this, [key](bool on) {
                AppSettings::instance().setValue(key, on ? QStringLiteral("True") : QStringLiteral("False"));
                AppSettings::instance().save();
            });
            connCol3->addWidget(c);
            return c;
        };
        mkAppChk(QStringLiteral("Auto Mute RX B-D on TX"), QStringLiteral("AnanAutoMuteOtherRxOnTx"),
                 QStringLiteral("Mutes receivers B ... D (and the sub receiver B') while transmitting.\n"
                                "Uncheck to keep hearing them -- e.g. to monitor your\n"
                                "transmit signal, or another band on the RX2 input.\n"
                                "The transmitting receiver (and its sub receiver) is always muted."));
        mkAppChk(QStringLiteral("Auto Mute RX A on VFO B-D TX"), QStringLiteral("AnanAutoMuteRxAOnOtherTx"),
                 QStringLiteral("Mutes receiver A (and the sub receiver A') while VFO B ... D transmits.\n"
                                "Uncheck to continue to hear RX A while transmitting\n"
                                "on another VFO."));
    }
    connCol1->addStretch(1);
    connCol2->addStretch(1);
    connCol3->addStretch(1);
    auto* connNone = new QLabel("This radio has no microphone or input options.");
    setTone(connNone, Tone::Hint);
    connNone->setVisible(false);
    cvb->addWidget(connNone);

    vbox->addWidget(modelGroup);
    vbox->addWidget(connGroup);

    // ANAN fork build 726 (operator, 25.11: "look how Quisk does it and make
    // the settings; the codec is an option, and we must assume every option
    // is fitted"): the Hermes-Lite 2's own settings, Quisk's set and names
    // (quisk_conf_defaults.py), shown only for a Hermes-Lite 2. Written
    // through hw.set {"hl2Options": {...}} (Hl2Backend::applyHl2Options).
    auto* hl2Group = new QGroupBox("Hermes Lite settings");
    hl2Group->setVisible(false);
    struct Hl2Widgets {
        QCheckBox* powerAmp = nullptr;
        QCheckBox* lowPwrTr = nullptr;
        QSpinBox* latency = nullptr;
        QSpinBox* hang = nullptr;
        QSpinBox* txLna = nullptr;
        QComboBox* pwm = nullptr;
        QCheckBox* sync = nullptr;
        QCheckBox* watchdog = nullptr;
        QCheckBox* reset = nullptr;
        QComboBox* iobRx = nullptr;
        QCheckBox* codec = nullptr;
        QCheckBox* filter = nullptr;
        QCheckBox* cl1 = nullptr;
        QCheckBox* atu = nullptr;
    };
    auto hl2W = std::make_shared<Hl2Widgets>();
    {
        auto* grid = new QGridLayout(hl2Group);
        grid->setHorizontalSpacing(10);
        grid->setVerticalSpacing(4);
        auto setHl2 = [apply](const QString& key, const QVariant& v) {
            apply(QVariantMap{{QStringLiteral("hl2Options"), QVariantMap{{key, v}}}});
        };
        int row = 0;
        auto check = [&](const char* text, const char* key, const char* tip) {
            auto* c = new QCheckBox(QString::fromLatin1(text));
            c->setToolTip(QString::fromLatin1(tip));
            grid->addWidget(c, row++, 0, 1, 2);
            const QString k = QString::fromLatin1(key);
            connect(c, &QCheckBox::toggled, this, [setHl2, k](bool on) { setHl2(k, on); });
            controls->append(c);
            return c;
        };
        auto spin = [&](const char* text, const char* key, int lo, int hi, const char* suffix,
                        const char* tip) {
            auto* l = new QLabel(QString::fromLatin1(text));
            auto* s = new QSpinBox;
            s->setRange(lo, hi);
            s->setSuffix(QString::fromLatin1(suffix));
            s->setKeyboardTracking(false);
            s->setToolTip(QString::fromLatin1(tip));
            grid->addWidget(l, row, 0);
            grid->addWidget(s, row++, 1);
            const QString k = QString::fromLatin1(key);
            connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this,
                    [setHl2, k](int v) { setHl2(k, v); });
            controls->append(s);
            return s;
        };
        auto combo = [&](const char* text, const char* key, const QStringList& items, const char* tip) {
            auto* l = new QLabel(QString::fromLatin1(text));
            auto* c = new QComboBox;
            AetherSDR::applyComboStyle(c);
            c->addItems(items);
            c->setToolTip(QString::fromLatin1(tip));
            grid->addWidget(l, row, 0);
            grid->addWidget(c, row++, 1);
            const QString k = QString::fromLatin1(key);
            connect(c, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [setHl2, k](int i) { setHl2(k, i); });
            controls->append(c);
            return c;
        };
        hl2W->powerAmp = check("Enable power amp", "powerAmp",
            "When on, the power amp is turned on and RF goes to the main antenna connector RF2.\n"
            "Otherwise low power RF goes to RF1.");
        hl2W->lowPwrTr = check("Disable T/R in low power", "lowPwrTrDisable",
            "No effect with the power amp on. With it off, the T/R relay stays in receive:\n"
            "RF output at RF1 and a separate receive input at RF2.");
        hl2W->latency = spin("Tx buffer latency", "txLatencyMs", 0, 127, " ms",
            "Latency of the transmit buffer in the radio (Quisk default 10 ms).");
        hl2W->hang = spin("PTT hang time", "pttHangMs", 0, 31, " ms",
            "Hang time for hardware push-to-talk (Quisk default 4 ms).");
        hl2W->txLna = spin("LNA during Tx", "txLnaDb", -12, 48, " dB",
            "The receive LNA gain while transmitting, -12..+48 dB. Use -12 for PureSignal.");
        // Bool kept as an index: 0 fan speed, 1 band indicator.
        hl2W->pwm = combo("Use PWM volts", "pwmBandIndicator",
                          {QStringLiteral("Fan speed"), QStringLiteral("Band indicator")},
            "The PWM variable voltage output: fan speed control or band indicator.\n"
            "With the AK4951 codec board this bit switches its loudspeaker instead.");
        hl2W->sync = check("Disable power supply sync", "disableSync",
            "The FPGA does not generate the switching frequency that moves the\n"
            "power supply's harmonics out of the amateur bands.");
        hl2W->watchdog = check("Disable watchdog", "disableWatchdog",
            "The radio stops sending when the host stops sending commands; this\n"
            "disables that. Normally off.");
        hl2W->reset = check("Reset on disconnect", "resetOnDisconnect",
            "The radio resets on each disconnect from the host. Normally off.");
        hl2W->iobRx = combo("IO board Rx input", "iobRxIn",
                            {QStringLiteral("J10 available"), QStringLiteral("HL2 Rx to J9"),
                             QStringLiteral("Use J9 and J10")},
            "N2ADR IO board: the receive input J9 and the PureSignal input J10.\n"
            "J10 available: the HL2 as usual; HL2 Rx to J9: receive from J9;\n"
            "Use J9 and J10: J9 on receive, J10 on transmit.");
        hl2W->codec = check("AK4951 audio codec board", "codec",
            "The HL2+ companion codec: speaker / headphones and the microphone at the radio.");
        hl2W->filter = check("N2ADR filter board", "filterBoard",
            "The filter board on the open-collector outputs (J16), switched by band.");
        hl2W->cl1 = check("CL1 external 10 MHz reference", "cl1",
            "Reprogram the clock to take a 10 MHz reference at CL1 (and give one at CL2).");
        hl2W->atu = check("Antenna tuner (AH-4) on the end plate", "atuAh4",
            "TUNE sends a tune request to an AH-4 compatible tuner on the HL2 end plate.");
        grid->setColumnStretch(2, 1);
    }
    vbox->addWidget(hl2Group);

    // Build 498 (operator, 18.11): "Codec Level Compensation" -- one more
    // global level for the audio sent to the radio's codec, under the title
    // bar's Codec volume. An application setting ("AnanCodecLevelCompDb"),
    // applied at once.
    {
        auto* codecGroup = new QGroupBox("Codec");
        auto* row = new QHBoxLayout(codecGroup);
        auto* lbl = new QLabel("Codec Level Compensation");
        auto* slider = new GuardedSlider(Qt::Horizontal);
        slider->setObjectName(QStringLiteral("ananCodecLevelComp"));
        slider->setAccessibleName(QStringLiteral("Codec Level Compensation"));
        slider->setRange(hl2::Hl2Backend::kCodecCompMinDb, hl2::Hl2Backend::kCodecCompMaxDb);
        slider->setToolTip(QStringLiteral(
            "Level of everything sent to the radio's codec (speaker / headphones),\n"
            "in addition to the Codec volume of the title bar. 0 dB = no change."));
        auto* val = new QLabel;
        val->setMinimumWidth(48);
        val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        const int db = std::clamp(
            AppSettings::instance().value(QStringLiteral("AnanCodecLevelCompDb"), 0).toInt(),
            hl2::Hl2Backend::kCodecCompMinDb, hl2::Hl2Backend::kCodecCompMaxDb);
        slider->setValue(db);
        auto show = [val](int v) {
            val->setText(QStringLiteral("%1%2 dB").arg(v > 0 ? QStringLiteral("+") : QString()).arg(v));
        };
        show(db);
        connect(slider, &QSlider::valueChanged, this, [this, show](int v) {
            show(v);
            AppSettings::instance().setValue(QStringLiteral("AnanCodecLevelCompDb"), v);
            AppSettings::instance().save();
            m_model->setCodecLevelCompDb(v);
        });
        // Build 521 (operator, 19.11): the size of the power sliders below.
        slider->setFixedWidth(110);
        row->addWidget(lbl);
        row->addWidget(slider);
        row->addWidget(val);
        row->addStretch(1);
        vbox->addWidget(codecGroup);
    }

    const QPointer<QComboBox> pageGuard(modelCombo);   // build 439 (was the Dither box)
    m_hl2HardwareReseed = [this, pageGuard, noRadioLbl, controls,
                           modelCombo, psNote, micPttChk, micTipChk, micBiasChk, micXlrChk,
                           spkAmpChk, gndChk, fullAttChk, fullAtt1Chk, txBypassChk, txBypass2Chk, psCouplerChk, connNone, connGroup, forceModelChk,
                           forceNote, hl2Group, hl2W] {
        if (!pageGuard)
            return;
        IRadioBackend* backend = m_model->backend();
        const bool haveRadio = !m_model->settingsScope().radioId().isEmpty();
        const bool canAsk = backend
            && m_model->backendDeclaresExtension(QStringLiteral("hl2"));
        if (!canAsk) {
            for (const QPointer<QWidget>& w : *controls) {
                if (w)
                    w->setEnabled(false);
            }
            if (noRadioLbl)
                noRadioLbl->setVisible(true);
            return;
        }

        // Correlated by request id, so a reply to an older request (a previous
        // radio) cannot fill the page.
        constexpr quint64 kHwRequestIdBase = 0x0300000000000000ull;
        static quint64 nextHwId = kHwRequestIdBase;
        const quint64 requestId = nextHwId++;
        auto* guard = new QObject(this);
        auto fill = [=](const QVariantMap& m) {
            {
                const QSignalBlocker bm(modelCombo);
                const QString model = m.value(QStringLiteral("ananModel")).toString();
                modelCombo->clear();
                modelCombo->addItems(m.value(QStringLiteral("ananModels")).toStringList());
                const int at = modelCombo->findText(model);
                if (at >= 0)
                    modelCombo->setCurrentIndex(at);
                if (m_hl2HardwareItem && !model.isEmpty())
                    m_hl2HardwareItem->setText(0, model);
            }
            psNote->setVisible(m.contains(QStringLiteral("ananPureSignal"))
                               && !m.value(QStringLiteral("ananPureSignal")).toBool());
            const bool orion = m.value(QStringLiteral("ananOrionMic")).toBool();
            const bool xlr = m.value(QStringLiteral("ananXlrMic")).toBool();
            const bool forced = m.value(QStringLiteral("ananForceModel")).toBool();
            {
                const QSignalBlocker bf(forceModelChk);
                forceModelChk->setChecked(forced);
            }
            // Build 723: a Hermes-Lite 2 is never driven as another type.
            forceModelChk->setVisible(!m.value(QStringLiteral("ananHermesLite")).toBool());
            const QString reported = m.value(QStringLiteral("ananReportedModel")).toString();
            forceNote->setText(QStringLiteral(
                "The radio reports itself as %1. It is driven as the type chosen above "
                "from the next connection.").arg(reported));
            forceNote->setVisible(forced);
            const bool adc2 = m.value(QStringLiteral("ananAdc2Bank")).toBool();
            for (QCheckBox* c : {micPttChk, micTipChk, micBiasChk, micXlrChk, spkAmpChk, gndChk})
                c->blockSignals(true);
            micPttChk->setChecked(!m.value(QStringLiteral("ananMicPttOff")).toBool());
            micTipChk->setChecked(m.value(QStringLiteral("ananMicTipPtt")).toBool());
            micBiasChk->setChecked(m.value(QStringLiteral("ananMicBias")).toBool());
            micXlrChk->setChecked(m.value(QStringLiteral("ananMicXlr")).toBool());
            spkAmpChk->setChecked(m.value(QStringLiteral("ananSpkAmpOff")).toBool());   // build 1208
            gndChk->setChecked(m.value(QStringLiteral("ananAdc2GndOnTx"), true).toBool());
            {   // build 542
                const QSignalBlocker b(fullAttChk);
                fullAttChk->setChecked(m.value(QStringLiteral("ananAdc2FullAttOnTx"), true).toBool());
                const QSignalBlocker b1(fullAtt1Chk);   // build 561
                fullAtt1Chk->setChecked(m.value(QStringLiteral("ananAdc1FullAttOnTx"), true).toBool());
            }
            {   // build 502
                const QSignalBlocker b1(txBypassChk), b2(psCouplerChk), b3(txBypass2Chk);
                txBypass2Chk->setChecked(m.value(QStringLiteral("ananTxBypassBpf2")).toBool());
                txBypassChk->setChecked(m.value(QStringLiteral("ananTxBypassBpf")).toBool());
                psCouplerChk->setChecked(m.value(QStringLiteral("ananPsCouplerOnTx")).toBool());
            }
            for (QCheckBox* c : {micPttChk, micTipChk, micBiasChk, micXlrChk, spkAmpChk, gndChk})
                c->blockSignals(false);
            micPttChk->setVisible(orion);
            micTipChk->setVisible(orion);
            micBiasChk->setVisible(orion);
            micXlrChk->setVisible(xlr);
            spkAmpChk->setVisible(m.value(QStringLiteral("ananSpkAmpAvail")).toBool());   // build 1208
            gndChk->setVisible(adc2);
            // ANAN fork build 671 (operator, 24.11: "I don't see the box for
            // the attenuator on transmit for the second receiver, and this is
            // an ANAN-100D"). OUR ERROR (542): it was shown with RX2's own
            // band-pass bank (7000DLE / 8000DLE / G2), like the ground relay.
            // The second ADC's step attenuator on transmit (P2 TX-specific
            // byte 58, P1 C0 0x1C) is there on every radio with two ADCs --
            // the ANAN-100D / 200D too; only the ground relay needs the bank.
            fullAttChk->setVisible(m.value(QStringLiteral("ananNumAdcs"), 2).toInt() >= 2);
            connNone->setVisible(false);   // build 502: the two TX options are always there
            // Build 726: a Hermes-Lite 2 has its own group instead of the
            // ANAN's connector options.
            const bool hl2 = m.value(QStringLiteral("ananHermesLite")).toBool();
            connGroup->setVisible(!hl2);
            hl2Group->setVisible(hl2);
            if (hl2) {
                const QVariantMap o = m.value(QStringLiteral("hl2Options")).toMap();
                const auto setC = [&o](QCheckBox* c, const char* k) {
                    const QSignalBlocker b(c);
                    c->setChecked(o.value(QLatin1String(k)).toBool());
                };
                const auto setS = [&o](QSpinBox* s, const char* k) {
                    const QSignalBlocker b(s);
                    s->setValue(o.value(QLatin1String(k)).toInt());
                };
                const auto setI = [](QComboBox* c, int i) {
                    const QSignalBlocker b(c);
                    c->setCurrentIndex(i);
                };
                setC(hl2W->powerAmp, "powerAmp");
                setC(hl2W->lowPwrTr, "lowPwrTrDisable");
                setS(hl2W->latency, "txLatencyMs");
                setS(hl2W->hang, "pttHangMs");
                setS(hl2W->txLna, "txLnaDb");
                setI(hl2W->pwm, o.value(QStringLiteral("pwmBandIndicator")).toBool() ? 1 : 0);
                setC(hl2W->sync, "disableSync");
                setC(hl2W->watchdog, "disableWatchdog");
                setC(hl2W->reset, "resetOnDisconnect");
                setI(hl2W->iobRx, o.value(QStringLiteral("iobRxIn")).toInt());
                setC(hl2W->codec, "codec");
                setC(hl2W->filter, "filterBoard");
                setC(hl2W->cl1, "cl1");
                setC(hl2W->atu, "atuAh4");
            }
            for (const QPointer<QWidget>& w : *controls) {
                if (w)
                    w->setEnabled(haveRadio);
            }
            // Build 267: the type is chosen only while forcedly assigned.
            modelCombo->setEnabled(haveRadio && forced);
            if (noRadioLbl)
                noRadioLbl->setVisible(!haveRadio);
            // Build 524: the options shown have changed with the radio.
            QTimer::singleShot(0, this, [this] { fitWidthToCurrentPage(); });
        };
        connect(backend, &IRadioBackend::extensionResult, guard,
                [guard, requestId, fill](quint64 id, const QVariant& result) {
            if (id != requestId)
                return;
            guard->deleteLater();
            fill(result.toMap());
        });
        connect(backend, &IRadioBackend::extensionError, guard,
                [guard, requestId](quint64 id, const QString&) {
            if (id != requestId)
                return;
            guard->deleteLater();   // leave the page as it stands
        });
        m_model->invokeBackendExtension(QStringLiteral("hl2"),
                                        QStringLiteral("hw.get"), requestId);
    };
    m_hl2HardwareReseed();

    connect(modelCombo, &QComboBox::currentTextChanged, this, [this, apply](const QString& model) {
        if (model.isEmpty())
            return;
        apply(QVariantMap{{QStringLiteral("ananModel"), model}});
        if (m_hl2HardwareItem)
            m_hl2HardwareItem->setText(0, model);
        // The options shown depend on the model.
        QTimer::singleShot(0, this, [this] {
            if (m_hl2HardwareReseed)
                m_hl2HardwareReseed();
        });
    });
    connect(micPttChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananMicPttOff"), !on}});
    });
    connect(micTipChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananMicTipPtt"), on}});
    });
    connect(micBiasChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananMicBias"), on}});
    });
    connect(micXlrChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananMicXlr"), on}});
    });
    connect(spkAmpChk, &QCheckBox::toggled, this, [apply](bool on) {   // build 1208
        apply(QVariantMap{{QStringLiteral("ananSpkAmpOff"), on}});
    });
    // Build 542: switching an RX2 protection off is confirmed first; "Cancel"
    // puts the tick back and nothing is sent.
    // Build 561: the receiver is named (RX1 has such an option too).
    auto rx2Guard = [this, apply](QCheckBox* chk, const QString& field, const QString& name,
                                  const QString& rx = QStringLiteral("RX2")) {
        connect(chk, &QCheckBox::toggled, this, [this, apply, chk, field, name, rx](bool on) {
            if (!on) {
                const auto answer = FramelessMessageBox::warning(
                    this, QStringLiteral("%1 input protection").arg(rx),
                    QStringLiteral("\"%1\" protects the %2 receiver input while transmitting.\n\n"
                                   "Switching this option off can, in some cases, damage the %2 "
                                   "receiver input. Do it only if you know why you need it.\n\n"
                                   "Switch it off?").arg(name, rx),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
                if (answer != QMessageBox::Yes) {
                    const QSignalBlocker b(chk);
                    chk->setChecked(true);
                    return;
                }
            }
            apply(QVariantMap{{field, on}});
        });
    };
    rx2Guard(gndChk, QStringLiteral("ananAdc2GndOnTx"), QStringLiteral("Ground RX2 When TX"));
    rx2Guard(fullAttChk, QStringLiteral("ananAdc2FullAttOnTx"), QStringLiteral("Full ATT RX2 when TX"));
    rx2Guard(fullAtt1Chk, QStringLiteral("ananAdc1FullAttOnTx"), QStringLiteral("Full ATT RX1 when TX"),
             QStringLiteral("RX1"));   // build 561
    connect(txBypassChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananTxBypassBpf"), on}});
    });
    connect(txBypass2Chk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananTxBypassBpf2"), on}});
    });
    connect(psCouplerChk, &QCheckBox::toggled, this, [apply](bool on) {
        apply(QVariantMap{{QStringLiteral("ananPsCouplerOnTx"), on}});
    });
    connect(forceModelChk, &QCheckBox::toggled, this, [this, apply, forceModelChk](bool on) {
        // Build 267: the warning, on turning it on only.
        if (on) {
            const auto answer = QMessageBox::warning(this, QStringLiteral("Forcedly assign the radio"),
                QStringLiteral(
                    "You are about to drive this radio as a type you choose, instead of the type "
                    "it reports.\n\n"
                    "Choosing the wrong radio type can seriously limit its functions and may even "
                    "damage the radio: the filter, attenuator, PA and power settings of another "
                    "type are sent to the hardware.\n\n"
                    "Use this only if you know the radio's hardware and firmware match the type "
                    "you select. The choice is remembered and applies from the next connection.\n\n"
                    "Continue?"),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (answer != QMessageBox::Yes) {
                const QSignalBlocker b(forceModelChk);
                forceModelChk->setChecked(false);
                return;
            }
        }
        apply(QVariantMap{{QStringLiteral("ananForceModel"), on}});
        // The combo's list, its lock and the options follow.
        QTimer::singleShot(0, this, [this] {
            if (m_hl2HardwareReseed)
                m_hl2HardwareReseed();
        });
    });

    // ANAN-100D port (operator, 31.10): per-band calibration groups, three
    // bands to a row (label + short slider + value), the last row two of the
    // same size. Each slider writes AppSettings "<prefix><band>" at once;
    // Hl2Backend reads it on its next drive / meter update.
    auto bandCalGroup = [this, vbox](const QString& title, const QString& prefix,
                                     int lo, int hi, int def, bool signedValue,
                                     const QString& tip,
                                     const std::function<void(QGridLayout*)>& header = {},
                                     const std::function<void(QGridLayout*, int, int)>& tail = {},
                                     const std::function<int(const QString&)>& defFor = {}) {
        auto* calGroup = new QGroupBox(title);
        auto* grid = new QGridLayout(calGroup);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(4);
        // Build 711: an optional first row above the band sliders.
        const int rowBase = header ? 1 : 0;
        if (header)
            header(grid);
        static const char* kBands[] = {"160m", "80m", "60m", "40m", "30m", "20m",
                                       "17m", "15m", "12m", "10m", "6m"};
        auto text = [signedValue](int v) {
            return signedValue && v > 0 ? QStringLiteral("+%1 %").arg(v)
                                        : QStringLiteral("%1 %").arg(v);
        };
        int idx = 0;
        for (const char* band : kBands) {
            const int row = rowBase + idx / 3;
            const int col = (idx % 3) * 3;
            ++idx;
            const QString b = QString::fromLatin1(band);
            const QString key = prefix + b;
            auto* lbl = new QLabel(b);
            lbl->setFixedWidth(34);
            auto* slider = new GuardedSlider(Qt::Horizontal);
            slider->setRange(lo, hi);
            slider->setFixedWidth(110);
            slider->setObjectName(prefix + b);
            slider->setAccessibleName(QStringLiteral("%1 %2").arg(title, b));
            slider->setToolTip(tip.arg(b));
            auto* val = new QLabel;
            val->setFixedWidth(38);
            val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            // Build 855: a per-band default where the group has one.
            const int d = defFor ? defFor(b) : def;
            const int v0 = std::clamp(AppSettings::instance().value(key, d).toInt(), lo, hi);
            slider->setValue(v0);
            val->setText(text(v0));
            connect(slider, &QSlider::valueChanged, this, [key, val, text](int v) {
                val->setText(text(v));
                auto& st = AppSettings::instance();
                st.setValue(key, v);
                st.save();
            });
            grid->addWidget(lbl, row, col);
            grid->addWidget(slider, row, col + 1);
            grid->addWidget(val, row, col + 2);
        }
        // Build 840: an extra slider in the next free cell (after 6 m).
        if (tail)
            tail(grid, rowBase + idx / 3, (idx % 3) * 3);
        grid->setColumnStretch(9, 1);   // spare width after the third column
        vbox->addWidget(calGroup);
    };
    // PA Level Calibration: per band the drive (0..100 % of the DUC drive
    // byte) that the RF / Tune power sliders reach at 100 %.
    // Build 725: a Hermes-Lite 2 keeps its own (Hl2Backend::ananPaCalPrefix).
    bandCalGroup(QStringLiteral("PA Level Calibration"), hl2::Hl2Backend::ananPaCalPrefix(),
                 0, 100, hl2::Hl2Backend::ananPaCalDefault(), false,
                 QStringLiteral("Maximum transmit level on %1: what the RF Power and Tune Power "
                                "sliders reach at 100 %, in percent of the full drive."),
                 {},
                 // ANAN fork build 840 (operator, 27.11: CW from the key ~20 %
                 // below TUNE): the drive trim of the radio's CW keyer, the
                 // last cell of the band rows.
                 [this](QGridLayout* grid, int row, int col) {
                     const QString key = QStringLiteral("AnanCwKeyDriveTrim");
                     auto* lbl = new QLabel(QStringLiteral("CW"));   // as wide as the band names
                     lbl->setFixedWidth(34);
                     auto* slider = new GuardedSlider(Qt::Horizontal);
                     slider->setRange(-30, 30);
                     slider->setFixedWidth(110);
                     slider->setObjectName(QStringLiteral("ananCwKeyDriveTrim"));
                     slider->setAccessibleName(QStringLiteral("PA Level Calibration CW Key"));
                     slider->setToolTip(QStringLiteral(
                         "CW from the key: in CW the radio's own keyer makes the carrier, a little\n"
                         "below the full scale of TUNE. This trims the drive while it does (all bands),\n"
                         "in percent of the drive: +12 % = +1 dB, about +25 % power. TUNE unchanged."));
                     auto* val = new QLabel;
                     val->setFixedWidth(38);
                     val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                     auto text = [](int v) {
                         return v > 0 ? QStringLiteral("+%1 %").arg(v) : QStringLiteral("%1 %").arg(v);
                     };
                     const int v0 = std::clamp(AppSettings::instance()
                                                   .value(key, hl2::Hl2Backend::ananCwKeyTrimDefault())
                                                   .toInt(), -30, 30);   // build 855
                     slider->setValue(v0);
                     val->setText(text(v0));
                     connect(slider, &QSlider::valueChanged, this, [key, val, text](int v) {
                         val->setText(text(v));
                         auto& st = AppSettings::instance();
                         st.setValue(key, v);
                         st.save();
                     });
                     grid->addWidget(lbl, row, col);
                     grid->addWidget(slider, row, col + 1);
                     grid->addWidget(val, row, col + 2);
                 },
                 // Build 855: the Odyssey-3's own per-band defaults.
                 [](const QString& band) { return hl2::Hl2Backend::ananPaCalDefault(band); });
    // PA Power Law as its mid-scale point (operator, 07.11, build 193): the
    // drive the RF Power and Tune sliders give at 50 %, in % of the calibrated
    // full drive (Hl2Backend::applyDrive). Every PA compresses differently, so
    // it is set per radio. Two wattmeter readings at slider 100 % and 50 %
    // correct it: the PA's law is W ~ drive^g, and with the mid point m in
    // force W50/W100 = m^g, so g = ln(W50/W100) / ln(m); half the power at
    // 50 % then needs m' = 0.5^(1/g).
    {
        using B = hl2::Hl2Backend;
        auto& st = AppSettings::instance();
        // Build 521 (operator, 19.11): named "Power Slider Law", and laid
        // out in four rows -- one setting per row, the buttons in the last.
        auto* lawGroup = new QGroupBox("Power Slider Law");
        auto* lv = new QVBoxLayout(lawGroup);
        lv->setSpacing(6);
        auto* lawGrid = new QGridLayout;
        lawGrid->setHorizontalSpacing(8);
        lawGrid->setVerticalSpacing(4);
        auto* midLbl = new QLabel("Drive at slider 50 %:");
        applyLabelStyle(midLbl);
        auto* mid = new QDoubleSpinBox;
        mid->setObjectName(QStringLiteral("ananPaMidDrive"));
        mid->setRange(B::kAnanPaMidDriveMin, B::kAnanPaMidDriveMax);
        mid->setDecimals(1);
        mid->setSingleStep(0.5);
        mid->setSuffix(QStringLiteral(" %"));
        mid->setValue(B::ananPaMidDrivePercent());
        mid->setToolTip(QStringLiteral(
            "Mid-scale of the RF Power and Tune sliders: the drive they give at 50 %,\n"
            "in percent of the drive set for 100 % by the PA Level Calibration.\n"
            "70.7 % = an ideal PA (power ~ drive^2). Lower for a PA that compresses.\n"
            "Default 46.7 % (measured on an ANAN-100D)."));
        // Build 725: the key and default of the radio as connected.
        const QString midKey = B::ananPaMidDriveKey();
        connect(mid, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [midKey](double v) {
            auto& s = AppSettings::instance();
            s.setValue(midKey, QString::number(v, 'f', 1));
            s.save();
        });
        auto* reset = new QPushButton("Default");
        reset->setToolTip(QStringLiteral("Back to %1 %").arg(B::ananPaMidDriveDefault(), 0, 'f', 1));
        connect(reset, &QPushButton::clicked, this, [mid] {
            mid->setValue(hl2::Hl2Backend::ananPaMidDriveDefault());
        });
        lawGrid->addWidget(midLbl, 0, 0);
        lawGrid->addWidget(mid, 0, 1);
        auto* m100Lbl = new QLabel("Measured at 100 %:");
        applyLabelStyle(m100Lbl);
        auto* w100 = new QDoubleSpinBox;
        w100->setRange(0.0, 2000.0);
        w100->setDecimals(1);
        w100->setSuffix(QStringLiteral(" W"));
        auto* m50Lbl = new QLabel("Measured at 50 %:");
        applyLabelStyle(m50Lbl);
        auto* w50 = new QDoubleSpinBox;
        w50->setRange(0.0, 2000.0);
        w50->setDecimals(1);
        w50->setSuffix(QStringLiteral(" W"));
        auto* calc = new QPushButton("Apply");
        calc->setToolTip(QStringLiteral(
            "With a wattmeter, on one band (TUNE is easiest): the power at slider 100 %\n"
            "and at slider 50 %, measured with the value above, then Apply."));
        connect(calc, &QPushButton::clicked, this, [mid, w100, w50] {
            const double a = w100->value(), b = w50->value();
            const double m = mid->value() / 100.0;
            if (a <= 0.0 || b <= 0.0 || b >= a || m <= 0.0 || m >= 1.0)
                return;
            const double g = std::log(b / a) / std::log(m);   // PA law W ~ drive^g
            if (!(g > 0.0))
                return;
            mid->setValue(std::clamp(100.0 * std::pow(0.5, 1.0 / g),
                                     hl2::Hl2Backend::kAnanPaMidDriveMin,
                                     hl2::Hl2Backend::kAnanPaMidDriveMax));
        });
        lawGrid->addWidget(m100Lbl, 1, 0);
        lawGrid->addWidget(w100, 1, 1);
        lawGrid->addWidget(m50Lbl, 2, 0);
        lawGrid->addWidget(w50, 2, 1);
        auto* btnRow = new QHBoxLayout;
        btnRow->addWidget(calc);
        btnRow->addWidget(reset);
        btnRow->addStretch(1);
        lawGrid->addLayout(btnRow, 3, 0, 1, 3);
        lawGrid->setColumnStretch(2, 1);
        lv->addLayout(lawGrid);
        auto* hint = new QLabel(
            "The same value is used for RF Power and Tune. Set so that slider 50 % gives half "
            "the power of slider 100 %; measure both points with the value in force, Apply "
            "corrects it. It takes effect at once.");
        setTone(hint, Tone::Hint);
        hint->setWordWrap(true);
        lv->addWidget(hint);
        vbox->addWidget(lawGroup);
    }

    // ANAN fork build 1071 (operator, 15.12: "for every ANAN, Red Pitaya,
    // Hermes Lite and Micron, a PA Protection group: Enable, an SWR threshold
    // 2..3, a power threshold 1 W .. Max Level"). Build 1072: what they do --
    // Hl2Backend::paProtectTick(). Build 1076 (operator, 15.12): moved here from
    // the Radio page, after Power Slider Law; this page is only shown for these
    // radios, so no check of its own.
    {
        auto* group = new QGroupBox(QStringLiteral("PA Protection"));
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);
        auto& st = AppSettings::instance();

        auto* enable = new QCheckBox(QStringLiteral("Enable"));
        enable->setChecked(st.value("PaProtectEnabled", "False").toString() == "True");
        enable->setToolTip(QStringLiteral(
            "Checked every 0.5 s (average SWR, peak power). With the forward power over the power threshold "
            "and the SWR over the SWR threshold, the power goes down to the power threshold "
            "(never below it); it comes back after 3 s in a row of SWR below the threshold. "
            "The first 0.5 s of each transmission are not judged. A change of band, transmit "
            "antenna or mode ends the hold. Not on TUNE."));
        grid->addWidget(enable, 0, 0, 1, 2);

        auto* swrLbl = new QLabel(QStringLiteral("SWR threshold:"));
        auto* swr = new QDoubleSpinBox;
        swr->setRange(2.0, 3.0);
        swr->setSingleStep(0.1);
        swr->setDecimals(1);
        swr->setPrefix(QStringLiteral("1 : "));
        swr->setKeyboardTracking(false);
        swr->setFixedWidth(90);
        swr->setValue(std::clamp(st.value("PaProtectSwr", "2.0").toDouble(), 2.0, 3.0));
        swr->setAccessibleName(QStringLiteral("PA protection SWR threshold"));
        grid->addWidget(swrLbl, 1, 0);
        grid->addWidget(swr, 1, 1);

        const int maxW = (m_model && ananPowerModelKnown(*m_model)) ? ananPowerMaxLevel(*m_model) : 120;
        auto* pwrLbl = new QLabel(QStringLiteral("Power threshold:"));
        auto* pwr = new QSpinBox;
        pwr->setRange(1, std::max(1, maxW));
        pwr->setSuffix(QStringLiteral(" W"));
        pwr->setKeyboardTracking(false);
        pwr->setFixedWidth(90);
        // Build 1072 (operator, 15.12): 10 W by default.
        pwr->setValue(std::clamp(st.value("PaProtectPowerW", "10").toInt(), 1, std::max(1, maxW)));
        pwr->setToolTip(QStringLiteral("1 W .. Max Level (%1 W, Power Meter Calibration below).").arg(maxW));
        pwr->setAccessibleName(QStringLiteral("PA protection power threshold"));
        grid->addWidget(pwrLbl, 2, 0);
        grid->addWidget(pwr, 2, 1);
        grid->setColumnStretch(2, 1);

        swr->setEnabled(enable->isChecked());
        pwr->setEnabled(enable->isChecked());
        connect(enable, &QCheckBox::toggled, this, [swr, pwr](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("PaProtectEnabled", on ? "True" : "False");
            s.save();
            swr->setEnabled(on);
            pwr->setEnabled(on);
        });
        connect(swr, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [](double v) {
            auto& s = AppSettings::instance();
            s.setValue("PaProtectSwr", QString::number(v, 'f', 1));
            s.save();
        });
        connect(pwr, qOverload<int>(&QSpinBox::valueChanged), this, [](int v) {
            auto& s = AppSettings::instance();
            s.setValue("PaProtectPowerW", QString::number(v));
            s.save();
        });
        for (auto* lbl : group->findChildren<QLabel*>()) {
            if (!hasTone(lbl))
                applyLabelStyle(lbl);
        }
        // Max Level below may change while the page is open: follow it.
        connect(this, &RadioSetupDialog::ananPowerMaxLevelChanged, pwr, [this, pwr] {
            const int top = (m_model && ananPowerModelKnown(*m_model)) ? ananPowerMaxLevel(*m_model) : 120;
            pwr->setRange(1, std::max(1, top));
            pwr->setToolTip(QStringLiteral("1 W .. Max Level (%1 W, Power Meter Calibration below).").arg(top));
        });
        vbox->addWidget(group);
    }

    // Power Meter Calibration: per band, the displayed forward power is
    // corrected by -50..+50 %; SWR is computed from the uncorrected readings.
    // ANAN fork build 711 (operator, 25.11): Max Level above the sliders --
    // the top of the power meters while transmitting (TX applet gauge,
    // needle S-meter, Multi Meter), red from Max Level / 1.2. Per ANAN
    // model (AnanRatedPower.h); default 120 W, Odyssey-3 60 W.
    const auto maxLevelRow = [this](QGridLayout* grid) {
        auto* lbl = new QLabel(QStringLiteral("Max Level"));
        auto* spin = new QSpinBox;
        spin->setRange(10, 2000);
        spin->setSingleStep(10);           // build 713: in tens of watts
        spin->setKeyboardTracking(false);  // a typed value counts once entered
        spin->setSuffix(QStringLiteral(" W"));
        spin->setFixedWidth(90);
        spin->setAccessibleName(QStringLiteral("Power meter max level"));
        const bool known = m_model && ananPowerModelKnown(*m_model);
        spin->setValue(known ? ananPowerMaxLevel(*m_model) : 120);
        spin->setEnabled(known);
        spin->setToolTip(known
            ? QStringLiteral("Top of the power meters while transmitting on this %1 "
                             "(TX applet, S-meter, Multi Meter); the red zone starts "
                             "at Max Level / 1.2. Default %2 W.")
                  .arg(m_model->backendCapabilities().model)
                  .arg(ananDefaultPowerMaxLevel(*m_model))
            : QStringLiteral("Connect an ANAN radio to set its power meters' top."));
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, spin](int v) {
            // Build 713 (operator, 25.11: "round the entered number to tens").
            const int rounded = std::max(10, (v + 5) / 10 * 10);
            if (rounded != v) {
                spin->setValue(rounded);   // comes back here with the rounded value
                return;
            }
            if (!m_model || !ananPowerModelKnown(*m_model))
                return;
            auto& st = AppSettings::instance();
            st.setValue(ananPowerMaxLevelKey(*m_model), v);
            st.save();
            emit ananPowerMaxLevelChanged();
        });
        auto* row = new QHBoxLayout;
        row->addWidget(lbl);
        row->addWidget(spin);
        row->addStretch(1);
        grid->addLayout(row, 0, 0, 1, 9);
    };
    bandCalGroup(QStringLiteral("Power Meter Calibration"), QStringLiteral("AnanPwrCal_"),
                 -50, 50, 0, true,
                 QStringLiteral("Correction of the forward power shown while transmitting on %1, "
                                "-50..+50 %. SWR is not affected."),
                 maxLevelRow);

    vbox->addStretch(1);
    return page;
}

// ── Droop Correction tab ────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildDroopCalibrationTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);



    auto* group = new QGroupBox("DDC0 Droop Correction");
    auto* gvb = new QVBoxLayout(group);
    gvb->setSpacing(8);

    {
        auto* intro = new QLabel(
            "This radio's DDC has a real amplitude droop near the edges of the "
            "displayed span. A correction derived from the radio's own gateware "
            "ships with AetherSDR and is applied automatically; sweeping here "
            "measures YOUR radio and replaces it. For the most "
            "accurate correction, disconnect the antenna or terminate it in a "
            "dummy load before starting — the sweep measures the receiver's own "
            "noise floor as a flat reference, and a live signal during the "
            "sweep will bias the correction for whichever rate it lands in.");
        applyLabelStyle(intro);
        intro->setWordWrap(true);
        gvb->addWidget(intro);
    }

    auto* noRadioLbl = new QLabel(
        "Connect the radio first. The calibration belongs to one physical "
        "radio, and there is no radio identity to store it against yet.");
    setTone(noRadioLbl, Tone::Error);
    noRadioLbl->setWordWrap(true);
    noRadioLbl->setVisible(false);
    gvb->addWidget(noRadioLbl);

    auto* startStopBtn = new QPushButton("Start Sweep");
    startStopBtn->setFixedWidth(120);
    // Description, NOT accessibleName: this button's text toggles between
    // "Start Sweep" and "Stop", and a screen reader takes a button's name
    // from its text unless one is set explicitly. A fixed name here would
    // freeze the announcement at "Start sweep" while the button actually
    // reads "Stop" -- worse than saying nothing. The description supplements
    // the live text instead of replacing it.
    startStopBtn->setAccessibleDescription(QStringLiteral(
        "Steps the radio through every DDC0 sample rate and measures the "
        "panadapter's edge droop at each one. Takes several minutes."));

    auto* progressBar = new QProgressBar;
    progressBar->setRange(0, 100);
    progressBar->setValue(0);
    progressBar->setTextVisible(false);
    progressBar->setFixedHeight(startStopBtn->sizeHint().height());
    // setTextVisible(false) leaves this with no text at all, so without a
    // name it is announced as an unlabelled progress bar.
    progressBar->setAccessibleName(QStringLiteral("Droop sweep progress"));

    auto* rowLayout = new QHBoxLayout;
    rowLayout->addWidget(startStopBtn);
    rowLayout->addWidget(progressBar, 1);
    gvb->addLayout(rowLayout);

    auto* statusLbl = new QLabel("Idle — no sweep has been run this session.");
    applyLabelStyle(statusLbl);
    statusLbl->setWordWrap(true);
    // Same reasoning as the Start button, for the same reason in reverse: a
    // QLabel's accessible name IS its text, and this label's text is the
    // live sweep status (including the failure reasons the calibrator
    // reports). Naming it would hide exactly the content worth hearing.
    statusLbl->setAccessibleDescription(QStringLiteral("Droop sweep status"));
    gvb->addWidget(statusLbl);

    auto* summaryLbl = new QLabel;
    setTone(summaryLbl, Tone::Hint);
    summaryLbl->setWordWrap(true);
    summaryLbl->setAccessibleDescription(QStringLiteral(
        "Measured correction per DDC0 rate"));
    gvb->addWidget(summaryLbl);

    auto* applyBtn = new QPushButton("Apply");
    applyBtn->setFixedWidth(90);
    applyBtn->setEnabled(false);
    // Static text, so a name is safe here -- and needed: "Apply" and
    // "Discard" alone say nothing about what is being applied or discarded.
    applyBtn->setAccessibleName(QStringLiteral("Apply the measured droop correction"));
    applyBtn->setToolTip(QStringLiteral(
        "Push the measured tables live and save them for this radio"));

    auto* cancelBtn = new QPushButton("Discard");
    cancelBtn->setFixedWidth(90);
    cancelBtn->setEnabled(false);
    cancelBtn->setAccessibleName(QStringLiteral("Discard the measured droop correction"));
    cancelBtn->setToolTip(QStringLiteral("Drop the measured (not yet applied) result"));

    auto* applyRow = new QHBoxLayout;
    applyRow->addWidget(applyBtn);
    applyRow->addWidget(cancelBtn);
    applyRow->addStretch(1);
    gvb->addLayout(applyRow);

    vbox->addWidget(group);

    auto update = [this, startStopBtn, progressBar, statusLbl, summaryLbl,
                   applyBtn, cancelBtn, noRadioLbl](const QVariantMap& state) {
        const bool available = droopCalibrationAvailable(m_model->backend());
        const bool running = available && state.value(QStringLiteral("running")).toBool();
        const bool hasResult = available && state.value(QStringLiteral("hasResult")).toBool();
        startStopBtn->setEnabled(available);
        startStopBtn->setText(running ? QStringLiteral("Stop") : QStringLiteral("Start Sweep"));
        startStopBtn->setProperty("droopRunning", running);
        applyBtn->setEnabled(hasResult && !running);
        cancelBtn->setEnabled(hasResult && !running);
        noRadioLbl->setVisible(!available);
        progressBar->setValue(available ? state.value(QStringLiteral("percent")).toInt() : 0);
        QString message = state.value(QStringLiteral("message")).toString();
        if (state.contains(QStringLiteral("error"))) {
            message = state.value(QStringLiteral("error")).toString();
        }
        statusLbl->setText(message.isEmpty()
            ? QStringLiteral("Idle — no sweep has been run this session.") : message);
        QStringList lines;
        if (available) {
            const QVariantList corrections = state.value(QStringLiteral("corrections")).toList();
            for (const QVariant& value : corrections) {
                const QVariantMap correction = value.toMap();
                // Tag the source per rate. A partial sweep leaves the rest on
                // the shipped default, and collapsing the two into one list
                // would hide which is which -- see AnanBackend::droopStatus().
                const bool measured =
                    correction.value(QStringLiteral("source")).toString()
                        == QLatin1String("measured");
                lines << QStringLiteral("%1 ksps: %2–%3 dB  (%4)")
                    .arg(correction.value(QStringLiteral("rateKsps")).toInt(), 4)
                    .arg(correction.value(QStringLiteral("minDb")).toDouble(), 0, 'f', 1)
                    .arg(correction.value(QStringLiteral("maxDb")).toDouble(), 0, 'f', 1)
                    .arg(measured ? QStringLiteral("measured")
                                  : QStringLiteral("shipped default"));
            }
        }
        summaryLbl->setText(lines.join(QStringLiteral("\n")));
    };
    auto request = [this, update](const QString& action) {
        update(requestDroopCalibration(m_model->backend(), action));
    };
    connect(startStopBtn, &QPushButton::clicked, this, [startStopBtn, request] {
        request(startStopBtn->property("droopRunning").toBool()
                    ? QStringLiteral("stop") : QStringLiteral("start"));
    });
    connect(applyBtn, &QPushButton::clicked, this, [request] {
        request(QStringLiteral("apply"));
    });
    connect(cancelBtn, &QPushButton::clicked, this, [request] {
        request(QStringLiteral("discard"));
    });

    // Rebind to the current neutral backend on reconnect. No captured ANAN
    // object survives a family switch; both entry points re-check capability.
    m_droopReseed = [this, update] {
        QObject::disconnect(m_droopStatusConnection);
        IRadioBackend* backend = m_model->backend();
        if (backend && backend->capabilities().family == QLatin1String("anan")
            && backend->capabilities().hostDroopCalibration) {
            m_droopStatusConnection = connect(backend, &IRadioBackend::extensionStatus, this,
                [this, backend, update](const QString& ns, const QString& kind,
                                        const QVariantMap& state) {
                    if (m_model->backend() == backend && ns == QLatin1String("anan")
                        && kind == QLatin1String("droop")) {
                        update(state);
                    }
                });
            update(droopCalibrationAvailable(backend)
                ? requestDroopCalibration(backend, QStringLiteral("status")) : QVariantMap{});
        } else {
            update({});
        }
    };
    m_droopReseed();

    vbox->addStretch(1);
    return page;
}

// ANAN-100D port: the "ANAN Front End" page (ANAN-G2 / AnanSettings) was
// removed with the G2 backend; the ANAN-100D runs on Hl2Backend.

// ── Audio tab ────────────────────────────────────────────────────────────────

namespace {

// Refill a PC-audio device combo from a live enumeration, keyed by device ID
// (rows reorder on hot-plug). Signals stay blocked: currentIndexChanged rebuilds
// the QAudioSource (#1114), and a device arriving must not re-point the engine
// (#2864); vanishing devices are handleAudioDeviceListChanged's job. The combo
// displays the engine's device, falling back to its own selection.
void repopulateAudioDeviceCombo(QComboBox* combo,
                                const QList<QAudioDevice>& devices,
                                const QAudioDevice& engineDevice)
{
    if (!combo)
        return;
    // Engine first. The combo's currentData() is better only between a click
    // and setInput/OutputDevice landing on the audio thread (#1114); otherwise
    // a reseed after applyAudioDeviceSelection (both setters emit) would keep
    // showing the old device while audio runs elsewhere.
    const QByteArray previousId = combo->currentData().toByteArray();
    QByteArray wantedId = engineDevice.id();
    if (wantedId.isEmpty())
        wantedId = previousId;

    QSignalBlocker blocker(combo);
    combo->clear();
    for (const auto& dev : devices)
        combo->addItem(dev.description(), dev.id());

    int idx = combo->findData(wantedId);
    if (idx < 0)
        idx = combo->findData(previousId);
    if (idx >= 0)
        combo->setCurrentIndex(idx);
}

} // namespace

QWidget* RadioSetupDialog::buildAudioTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);

    // ── Radio Audio Outputs ──────────────────────────────────────────────
    auto* outGroup = new QGroupBox("Radio Audio Outputs");
    auto* outLayout = new QVBoxLayout(outGroup);

    // Line Out
    auto* lineoutRow = new QHBoxLayout;
    auto* lineoutLabel = new QLabel("Line Out:");
    applyLabelStyle(lineoutLabel);
    lineoutLabel->setFixedWidth(90);
    auto* lineoutSlider = new GuardedSlider(Qt::Horizontal);
    lineoutSlider->setRange(0, 100);
    lineoutSlider->setValue(m_model->lineoutGain());
    auto* lineoutValue = makeValueLabel(QString::number(m_model->lineoutGain()));
    lineoutValue->setFixedWidth(30);
    auto* lineoutMute = new QPushButton("Mute");
    lineoutMute->setCheckable(true);
    lineoutMute->setChecked(m_model->lineoutMute());
    lineoutMute->setFixedWidth(50);
    setButtonRole(lineoutMute, ButtonRole::Mute);
    lineoutRow->addWidget(lineoutLabel);
    lineoutRow->addWidget(lineoutSlider, 1);
    lineoutRow->addWidget(lineoutValue);
    lineoutRow->addWidget(lineoutMute);
    outLayout->addLayout(lineoutRow);

    connect(lineoutSlider, &QSlider::valueChanged, this, [this, lineoutValue](int v) {
        lineoutValue->setText(QString::number(v));
        m_model->setLineoutGain(v);
    });
    connect(lineoutMute, &QPushButton::toggled, m_model, &RadioModel::setLineoutMute);
    // Dimmed, never hidden, on a radio with no line out of its own; re-applied
    // live because this dialog can stay open across a reconnect.
    auto applyLineoutAvailability = [this, lineoutLabel, lineoutSlider,
                                     lineoutValue, lineoutMute] {
        const bool available = AetherSDR::lineoutControlsAvailable(
            m_model->isConnected(), m_model->hasCommandPlane(),
            m_model->backendCapabilities().lineoutControl.has_value());
        const QString reason = available
            ? QString()
            : QStringLiteral("Unavailable: this radio has no line out "
                             "AetherSDR can control.");
        for (QWidget* w : {static_cast<QWidget*>(lineoutLabel),
                           static_cast<QWidget*>(lineoutSlider),
                           static_cast<QWidget*>(lineoutValue),
                           static_cast<QWidget*>(lineoutMute)}) {
            w->setEnabled(available);
            w->setToolTip(reason);
            w->setAccessibleDescription(reason);
        }
    };
    applyLineoutAvailability();
    connect(m_model, &RadioModel::connectionStateChanged, lineoutMute,
            applyLineoutAvailability);
    connect(m_model, &RadioModel::capabilitiesChanged, lineoutMute,
            applyLineoutAvailability);

    // Headphone
    auto* hpRow = new QHBoxLayout;
    auto* hpLabel = new QLabel("Headphone:");
    applyLabelStyle(hpLabel);
    hpLabel->setFixedWidth(90);
    auto* hpSlider = new GuardedSlider(Qt::Horizontal);
    hpSlider->setRange(0, 100);
    hpSlider->setValue(m_model->headphoneGain());
    auto* hpValue = makeValueLabel(QString::number(m_model->headphoneGain()));
    hpValue->setFixedWidth(30);
    auto* hpMute = new QPushButton("Mute");
    hpMute->setCheckable(true);
    hpMute->setChecked(m_model->headphoneMute());
    hpMute->setFixedWidth(50);
    setButtonRole(hpMute, ButtonRole::Mute);
    hpRow->addWidget(hpLabel);
    hpRow->addWidget(hpSlider, 1);
    hpRow->addWidget(hpValue);
    hpRow->addWidget(hpMute);
    outLayout->addLayout(hpRow);

    connect(hpSlider, &QSlider::valueChanged, this, [this, hpValue](int v) {
        hpValue->setText(QString::number(v));
        m_model->setHeadphoneGain(v);
    });
    connect(hpMute, &QPushButton::toggled, m_model, &RadioModel::setHeadphoneMute);

    // Dimmed, never hidden, on a radio with no headphone output: the title
    // bar's predicate and its two reasons (MixerControlAvailability.h), one
    // for the level and one for the mute.
    auto applyHeadphoneAvailability = [this, hpLabel, hpSlider, hpValue, hpMute] {
        const bool available = AetherSDR::headphoneControlsAvailable(
            m_model->isConnected(), m_model->hasCommandPlane());
        const QString levelReason = available
            ? QString()
            : QString::fromLatin1(AetherSDR::kHeadphoneLevelUnavailableReason);
        const QString muteReason = available
            ? QString()
            : QString::fromLatin1(AetherSDR::kHeadphoneMuteUnavailableReason);
        for (QWidget* w : {static_cast<QWidget*>(hpLabel),
                           static_cast<QWidget*>(hpSlider),
                           static_cast<QWidget*>(hpValue)}) {
            w->setEnabled(available);
            w->setToolTip(levelReason);
            w->setAccessibleDescription(levelReason);
        }
        hpMute->setEnabled(available);
        hpMute->setToolTip(muteReason);
        hpMute->setAccessibleDescription(muteReason);
    };
    applyHeadphoneAvailability();
    connect(m_model, &RadioModel::connectionStateChanged, hpMute,
            applyHeadphoneAvailability);

    // Front Speaker (mute only) — only on M-suffix models with built-in speaker
    // M-suffix models have a built-in front speaker (6400M, 6600M, 8400M, 8600M, AU-510M, AU-520M)
    bool hasFrontSpeaker = m_model->model().endsWith("M", Qt::CaseInsensitive);
    if (hasFrontSpeaker) {
        auto* spkRow = new QHBoxLayout;
        auto* spkLabel = new QLabel("Front Speaker:");
        applyLabelStyle(spkLabel);
        spkLabel->setFixedWidth(90);
        auto* spkMute = new QPushButton("Mute");
        spkMute->setCheckable(true);
        spkMute->setChecked(m_model->frontSpeakerMute());
        spkMute->setFixedWidth(50);
        setButtonRole(spkMute, ButtonRole::Mute);
        spkRow->addWidget(spkLabel);
        spkRow->addStretch(1);
        spkRow->addWidget(spkMute);
        outLayout->addLayout(spkRow);
        connect(spkMute, &QPushButton::toggled, m_model, &RadioModel::setFrontSpeakerMute);
    }

    // Update from radio status
    connect(m_model, &RadioModel::audioOutputChanged, this,
            [this, lineoutSlider, lineoutValue, lineoutMute,
             hpSlider, hpValue, hpMute] {
        QSignalBlocker b1(lineoutSlider), b2(lineoutMute),
                       b3(hpSlider), b4(hpMute);
        lineoutSlider->setValue(m_model->lineoutGain());
        lineoutValue->setText(QString::number(m_model->lineoutGain()));
        lineoutMute->setChecked(m_model->lineoutMute());
        hpSlider->setValue(m_model->headphoneGain());
        hpValue->setText(QString::number(m_model->headphoneGain()));
        hpMute->setChecked(m_model->headphoneMute());
    });

    // ANAN-100D port: "Radio Audio Outputs" (Flex line out / headphone /
    // front speaker) removed from the page (operator, 31.10). Kept alive in a
    // hidden holder so the status wiring above stays valid.
    auto* flexAudioHidden = new QWidget(page);
    flexAudioHidden->hide();
    auto* flexAudioHiddenBox = new QVBoxLayout(flexAudioHidden);
    flexAudioHiddenBox->addWidget(outGroup);

    // ── Audio Compression ────────────────────────────────────────────────
    {
        auto* compGroup = new QGroupBox("Audio Compression (SmartLink / tailnet)");
        compGroup->setToolTip(QStringLiteral(
            "Auto uses Opus for SmartLink and for a radio reached over a tailnet, and "
            "uncompressed audio on the local network. Until you choose, a radio reached "
            "over a tailnet gets Opus."));
        m_audioCompressionGroup = compGroup;
        auto* compLayout = new QHBoxLayout(compGroup);
        compLayout->setSpacing(4);

        // Never chosen: show what applies to this connection (Opus over a
        // tailnet, uncompressed otherwise; RFC #6271 D4) without saving it.
        QString current = AppSettings::instance().value("AudioCompression", "None").toString();
        if (!AppSettings::instance().contains(QStringLiteral("AudioCompression"))) {
            current = (m_model->isConnected() && m_model->audioCompressionParam() == "opus")
                ? QStringLiteral("Opus") : QStringLiteral("None");
        }


        auto* autoBtn = new QPushButton("Auto");
        autoBtn->setCheckable(true); autoBtn->setChecked(current == "Auto");
        setButtonRole(autoBtn, ButtonRole::Select);
        auto* noneBtn = new QPushButton("Uncompressed");
        noneBtn->setCheckable(true); noneBtn->setChecked(current == "None");
        setButtonRole(noneBtn, ButtonRole::Select);
        auto* opusBtn = new QPushButton("Opus");
        opusBtn->setCheckable(true); opusBtn->setChecked(current == "Opus");
        setButtonRole(opusBtn, ButtonRole::Select);

        auto setComp = [autoBtn, noneBtn, opusBtn](const QString& val) {
            QSignalBlocker b1(autoBtn), b2(noneBtn), b3(opusBtn);
            autoBtn->setChecked(val == "Auto");
            noneBtn->setChecked(val == "None");
            opusBtn->setChecked(val == "Opus");
            auto& s = AppSettings::instance();
            s.setValue("AudioCompression", val);
            s.save();
        };

        connect(autoBtn, &QPushButton::clicked, this, [setComp]() { setComp("Auto"); });
        connect(noneBtn, &QPushButton::clicked, this, [setComp]() { setComp("None"); });
        connect(opusBtn, &QPushButton::clicked, this, [setComp]() { setComp("Opus"); });

        compLayout->addWidget(autoBtn);
        compLayout->addWidget(noneBtn);
        compLayout->addWidget(opusBtn);
        compLayout->addStretch();

        auto* hint = new QLabel("Auto = Opus on SmartLink or a tailnet, uncompressed on LAN");
        setTone(hint, Tone::Hint);
        compLayout->addWidget(hint);

        vbox->addWidget(compGroup);
        // Show only after parenting: a visible parentless widget is a transient window.
        compGroup->setVisible(!m_model->isConnected()
                              || m_model->backendCapabilities().hasAudioCompression);
    }

    // The two connection-wide switches share a group rather than sitting
    // loose between groups.
    auto* connectionGroup = new QGroupBox("Connection");
    auto* connectionBox = new QVBoxLayout(connectionGroup);
    connectionBox->setSpacing(6);
    // ANAN-100D port: "Connection" (packet-loss concealment for Flex VITA
    // audio, prevent-sleep) removed from the page (operator, 31.10). Prevent
    // sleep keeps its stored value (default on).
    flexAudioHiddenBox->addWidget(connectionGroup);

    // ── Packet-Loss Concealment ─────────────────────────────────────────
    // Fades dropped VITA-49 audio packets to silence (uncompressed) or
    // calls libopus native PLC (Opus) instead of splicing the next packet
    // directly. Cuts the broadband click on lossy WAN/SmartLink. (#2731)
    {
        auto* plcCheck = new QCheckBox(
            "Smooth packet loss (conceal dropped audio packets)");
        plcCheck->setToolTip(
            "When the radio's audio stream loses a UDP packet, fade the gap\n"
            "to silence (uncompressed) or synthesize a perceptually smooth\n"
            "fill with libopus PLC (Opus) instead of splicing the next packet\n"
            "directly. Reduces the high-pitch click that the splice produces\n"
            "on lossy WAN/SmartLink links. Capped at ~80 ms before the audio\n"
            "drops to clean silence.");
        plcCheck->setChecked(
            AppSettings::instance()
                .value("AudioPacketLossConcealment", "True").toString() == "True");
        connect(plcCheck, &QCheckBox::toggled, this, [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("AudioPacketLossConcealment", on ? "True" : "False");
            s.save();
            // PanadapterStream lives on the network worker thread (#502);
            // route the toggle through QueuedConnection so the atomic and
            // map mutations happen on the owning thread.
            if (m_model && m_model->panStream()) {
                QMetaObject::invokeMethod(
                    m_model->panStream(),
                    [stream = m_model->panStream(), on]() {
                        stream->setPacketLossConcealment(on);
                    },
                    Qt::QueuedConnection);
            }
        });
        connectionBox->addWidget(plcCheck);
    }

    // ── Prevent Sleep ───────────────────────────────────────────────────
    // On by default (#6192). Idle sleep is the only thing this governs:
    // keepAppActive() stops App Nap / power throttling for the app's
    // lifetime but never blocks sleep.
    {
        auto* sleepCheck = new QCheckBox("Prevent system sleep while connected");
        sleepCheck->setToolTip("Hold a system power assertion to prevent idle sleep\n"
                               "while connected to a radio. Keeps TCP/UDP/audio\n"
                               "streams alive during long sessions.");
        sleepCheck->setChecked(RadioModel::sleepInhibitWhileConnected());
        connect(sleepCheck, &QCheckBox::toggled, this, [this](bool on) {
            m_model->setSleepInhibitWhileConnected(on);
        });
        connectionBox->addWidget(sleepCheck);
    }

    // ── PC Audio Devices ────────────────────────────────────────────────
    auto* pcGroup = new QGroupBox("PC Audio Devices");
    auto* pcLayout = new QVBoxLayout(pcGroup);

    // Input device
    auto* inRow = new QHBoxLayout;
    auto* inLabel = new QLabel("Input:");
    applyLabelStyle(inLabel);
    inLabel->setFixedWidth(90);
    auto* inCombo = new QComboBox;
    AetherSDR::applyComboStyle(inCombo);
    // Filled by reseedAudioDeviceCombos below, not from a snapshot taken here.
    inRow->addWidget(inLabel);
    inRow->addWidget(inCombo, 1);
    pcLayout->addLayout(inRow);

    // Output device
    auto* outRow = new QHBoxLayout;
    auto* outLabel = new QLabel("Output:");
    applyLabelStyle(outLabel);
    outLabel->setFixedWidth(90);
    auto* outCombo = new QComboBox;
    AetherSDR::applyComboStyle(outCombo);
    // Filled by reseedAudioDeviceCombos below, not from a snapshot taken here.
    outRow->addWidget(outLabel);
    outRow->addWidget(outCombo, 1);
    pcLayout->addLayout(outRow);

    auto* promptCheck = new QCheckBox("Prompt on Audio Device Changes");
    promptCheck->setToolTip("Show the Audio Device Detected dialog when a new PC audio device appears.");
    const bool suppressAudioDeviceNotifications =
        AppSettings::instance()
            .value(kSuppressAudioDeviceNotificationsKey, "False")
            .toString() == "True";
    promptCheck->setChecked(!suppressAudioDeviceNotifications);
    connect(promptCheck, &QCheckBox::toggled, this, [](bool on) {
        auto& s = AppSettings::instance();
        s.setValue(kSuppressAudioDeviceNotificationsKey, on ? "False" : "True");
        s.save();
    });
    pcLayout->addWidget(promptCheck);

    // ── Keep both combos level with the platform ──────────────────────
    // This page is built ONCE per process (buildDeferredTab erases the builder,
    // #1776) and the dialog is a showOrRaisePersistent singleton that is hidden
    // rather than destroyed. A list enumerated at build time is therefore the
    // list the user sees for the rest of the session: connect a headset with
    // this pane open and it never appears — and closing and reopening Settings
    // does not bring it back either, because nothing is rebuilt. Watch the
    // platform instead of trusting one snapshot.
    auto reseedAudioDeviceCombos = [this, inCombo, outCombo] {
        const QAudioDevice curIn = m_audio ? m_audio->inputDevice() : QAudioDevice();
        const QAudioDevice curOut = m_audio ? m_audio->outputDevice() : QAudioDevice();
        repopulateAudioDeviceCombo(inCombo, QMediaDevices::audioInputs(),
            curIn.isNull() ? QMediaDevices::defaultAudioInput() : curIn);
        repopulateAudioDeviceCombo(outCombo, QMediaDevices::audioOutputs(),
            curOut.isNull() ? QMediaDevices::defaultAudioOutput() : curOut);
    };
    reseedAudioDeviceCombos();

    std::function<void()> refreshAudioDeviceCombos;
    {
        // One QMediaDevices per built page, parented to the group box. That it
        // is constructed HERE and not in the dialog constructor is the whole
        // point of #1776: hardware probing happens when the user opens the
        // Audio page, never before.
        auto* audioDeviceMonitor = new QMediaDevices(pcGroup);
        auto* settle = new QTimer(pcGroup);
        settle->setSingleShot(true);
        // Deliberately trails MainWindow::setupAudioDeviceChangeMonitor's own
        // 750 ms settle: when a removal forces the engine back to the default
        // we want to show the device it ended up on, not the one that vanished.
        settle->setInterval(900);
        refreshAudioDeviceCombos = [settle, inCombo, outCombo, reseedAudioDeviceCombos] {
            // Never pull the list out from under an open dropdown. PipeWire can
            // churn device IDs continuously (#2864); a combo that rebuilds
            // while the user is reading it is worse than one that waits.
            const bool popupOpen =
                inCombo->view()->isVisible() || outCombo->view()->isVisible();
            if (popupOpen) {
                settle->start();
                return;
            }
            reseedAudioDeviceCombos();
        };
        connect(settle, &QTimer::timeout, this, refreshAudioDeviceCombos);
        connect(audioDeviceMonitor, &QMediaDevices::audioInputsChanged,
                settle, qOverload<>(&QTimer::start));
        connect(audioDeviceMonitor, &QMediaDevices::audioOutputsChanged,
                settle, qOverload<>(&QTimer::start));
    }
    if (m_audio) {
        // The SELECTION can go stale without the list changing at all: the
        // hot-plug prompt and resetMissingAudioDevicesToDefault both re-point
        // the engine behind this pane's back. Queued across the audio thread.
        connect(m_audio, &AudioEngine::inputDeviceChanged, this,
                refreshAudioDeviceCombos);
        connect(m_audio, &AudioEngine::outputDeviceChanged, this,
                refreshAudioDeviceCombos);
    }
    // Same contract as m_calibrationReseed: re-read on every show, so a change
    // that landed while the dialog was hidden cannot survive a close and reopen.
    m_audioDeviceReseed = refreshAudioDeviceCombos;

    // Wire device changes to AudioEngine
    if (m_audio) {
        // Route through QueuedConnection so setInputDevice/setOutputDevice
        // execute on the audio worker thread, preventing use-after-free on
        // macOS CoreAudio when switching devices from the GUI thread (#1114).
        // Resolve the choice by device ID against a LIVE enumeration. These
        // lambdas used to capture the build-time device list by value and index
        // into it, which is only correct while the combo can never be refilled.
        auto applyChoice = [this](const QByteArray& id, bool input) {
            const QList<QAudioDevice> devices =
                input ? QMediaDevices::audioInputs() : QMediaDevices::audioOutputs();
            for (const QAudioDevice& dev : devices) {
                if (dev.id() != id)
                    continue;
                // Still queued onto the audio thread: switching a device from
                // the GUI thread is a use-after-free on macOS CoreAudio (#1114).
                QMetaObject::invokeMethod(m_audio, [this, dev, input]() {
                    if (input)
                        m_audio->setInputDevice(dev);
                    else
                        m_audio->setOutputDevice(dev);
                }, Qt::QueuedConnection);
                return;
            }
            // The device vanished between the reseed that offered it and the
            // click that chose it. Nothing to do but say so: without this the
            // symptom is "I picked it and nothing happened", with no trace.
            qCWarning(lcAudio)
                << "RadioSetupDialog: chosen" << (input ? "input" : "output")
                << "device" << id << "is no longer enumerable; selection dropped";
        };
        connect(inCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [inCombo, applyChoice](int idx) {
            if (idx >= 0)
                applyChoice(inCombo->itemData(idx).toByteArray(), true);
        });
        connect(outCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [outCombo, applyChoice](int idx) {
            if (idx >= 0)
                applyChoice(outCombo->itemData(idx).toByteArray(), false);
        });
    }

    // Audio Boost toggle
    {
        auto* boostRow = new QHBoxLayout;
        auto* boostLabel = new QLabel("Audio Boost:");
        applyLabelStyle(boostLabel);
        boostLabel->setFixedWidth(90);
        bool boostOn = AppSettings::instance().value("AudioBoost", "False").toString() == "True";
        auto* boostBtn = new QPushButton(boostOn ? "Enabled" : "Disabled");
        boostBtn->setCheckable(true);
        boostBtn->setChecked(boostOn);
        boostBtn->setToolTip("Apply 50% software gain boost to PC audio output.\n"
                             "Compensates for lower levels with AGC-controlled audio.");
        connect(boostBtn, &QPushButton::toggled, this, [this, boostBtn](bool on) {
            boostBtn->setText(on ? "Enabled" : "Disabled");
            auto& s = AppSettings::instance();
            s.setValue("AudioBoost", on ? "True" : "False");
            s.save();
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [this, on]() {
                    m_audio->setRxBoost(on);
                }, Qt::QueuedConnection);
            }
        });
        boostRow->addWidget(boostLabel);
        boostRow->addWidget(boostBtn);
        boostRow->addStretch(1);
        pcLayout->addLayout(boostRow);
    }

#ifdef Q_OS_WIN
    // ANAN fork build 602 (operator, 21.11: "add to the sound options, where
    // the sound card is set up, the exclusive mode setting"): the PC output
    // in WASAPI exclusive mode, as Thetis' VAC offers it.
    {
        auto* exRow = new QHBoxLayout;
        auto* exLabel = new QLabel("Exclusive:");
        applyLabelStyle(exLabel);
        exLabel->setFixedWidth(90);
        const bool exOn = AppSettings::instance().value("AudioRxExclusive", "False").toString() == "True";
        auto* exBtn = new QPushButton(exOn ? "Enabled" : "Disabled");
        exBtn->setCheckable(true);
        exBtn->setChecked(exOn);
        exBtn->setToolTip("WASAPI exclusive mode for the PC audio output: the sound card is\n"
                          "driven directly, without the Windows mixer -- lower latency.\n"
                          "While it is on, no other program (and not the PC CW sidetone\n"
                          "or Quindar tone on the same card) can play on this card.\n"
                          "If the card refuses, the normal shared output is used.");
        auto* exHint = new QLabel("(lower latency; the card is not shared)");
        setTone(exHint, Tone::Hint);
        connect(exBtn, &QPushButton::toggled, this, [this, exBtn](bool on) {
            exBtn->setText(on ? "Enabled" : "Disabled");
            auto& s = AppSettings::instance();
            s.setValue("AudioRxExclusive", on ? "True" : "False");
            s.save();
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [this, on]() {
                    m_audio->setRxExclusiveMode(on);
                }, Qt::QueuedConnection);
            }
        });
        exRow->addWidget(exLabel);
        exRow->addWidget(exBtn);
        exRow->addWidget(exHint);
        exRow->addStretch(1);
        pcLayout->addLayout(exRow);
    }
#endif

    // Audio Buffer (ms)
    {
        auto* bufRow = new QHBoxLayout;
        auto* bufLabel = new QLabel("Audio Buffer:");
        applyLabelStyle(bufLabel);
        bufLabel->setFixedWidth(90);
        int bufMs = AppSettings::instance().value("AudioBufferMs", "100").toInt();
        auto* bufEdit = new QLineEdit(QString::number(bufMs));
        bufEdit->setFixedWidth(50);
        auto* bufUnit = new QLabel("ms");
        applyLabelStyle(bufUnit);
        auto* bufHint = new QLabel("(50–1000, increase for VPN/SmartLink jitter)");
        setTone(bufHint, Tone::Hint);
        connect(bufEdit, &QLineEdit::editingFinished, this, [this, bufEdit] {
            int val = qBound(50, bufEdit->text().toInt(), 1000);
            bufEdit->setText(QString::number(val));
            auto& s = AppSettings::instance();
            s.setValue("AudioBufferMs", QString::number(val));
            s.save();
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [this, val]() {
                    m_audio->setRxBufferCapMs(val);
                }, Qt::QueuedConnection);
            }
        });
        bufRow->addWidget(bufLabel);
        bufRow->addWidget(bufEdit);
        bufRow->addWidget(bufUnit);
        bufRow->addWidget(bufHint);
        bufRow->addStretch(1);
        pcLayout->addLayout(bufRow);
    }

    // ANAN fork build 994 (operator: "put both settings into the sound
    // options, up to the user"): short breaks right after the switch to
    // receive on some cards / virtual mixers. The receive pre-roll after a
    // transmission, and (Windows) the sound card buffer of the shared output.
    {
        auto* preRow = new QHBoxLayout;
        auto* preLabel = new QLabel("RX Pre-roll:");
        applyLabelStyle(preLabel);
        preLabel->setFixedWidth(90);
        auto* preCombo = new QComboBox;
        const int preValues[] = {0, 20, 30, 40, 60, 80};
        for (int v : preValues)
            preCombo->addItem(v == 0 ? QStringLiteral("Off") : QString::number(v), v);
        const int preMs = AppSettings::instance().value("AudioPostTxPrerollMs", "0").toInt();
        int preIdx = preCombo->findData(preMs);
        preCombo->setCurrentIndex(preIdx >= 0 ? preIdx : 0);
        preCombo->setToolTip("After a transmission the receive audio is held until this much\n"
                             "is queued, then played. A small extra delay on receive, but no\n"
                             "short breaks right after the switch to receive when the sound\n"
                             "card (or a virtual mixer) needs more data in hand.\n"
                             "Off: receive starts at once (lowest delay).\n"
                             "Stays below Audio Buffer minus 20 ms.");
        auto* preUnit = new QLabel("ms");
        applyLabelStyle(preUnit);
        auto* preHint = new QLabel("(after TX; raise if receive starts with breaks)");
        setTone(preHint, Tone::Hint);
        connect(preCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, preCombo](int) {
            const int val = preCombo->currentData().toInt();
            auto& s = AppSettings::instance();
            s.setValue("AudioPostTxPrerollMs", QString::number(val));
            s.save();
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [this, val]() {
                    m_audio->setRxPostTxPrerollMs(val);
                }, Qt::QueuedConnection);
            }
        });
        preRow->addWidget(preLabel);
        preRow->addWidget(preCombo);
        preRow->addWidget(preUnit);
        preRow->addWidget(preHint);
        preRow->addStretch(1);
        pcLayout->addLayout(preRow);
    }

#ifdef Q_OS_WIN
    {
        auto* devRow = new QHBoxLayout;
        auto* devLabel = new QLabel("Card Buffer:");
        applyLabelStyle(devLabel);
        devLabel->setFixedWidth(90);
        auto* devCombo = new QComboBox;
        const int devValues[] = {20, 30, 50, 80, 100};
        for (int v : devValues)
            devCombo->addItem(QString::number(v), v);
        const int devMs = AppSettings::instance().value("AudioDeviceBufferMs", "30").toInt();
        int devIdx = devCombo->findData(devMs);
        devCombo->setCurrentIndex(devIdx >= 0 ? devIdx : devCombo->findData(30));
        devCombo->setToolTip("The sound card buffer of the normal (shared) PC audio output.\n"
                             "Larger: fewer dropouts with cards or virtual mixers that take\n"
                             "audio in big blocks, at the cost of more delay on receive.\n"
                             "Not used in exclusive mode. Changing it reopens the output.");
        auto* devUnit = new QLabel("ms");
        applyLabelStyle(devUnit);
        auto* devHint = new QLabel("(shared output; default 30)");
        setTone(devHint, Tone::Hint);
        connect(devCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, devCombo](int) {
            const int val = devCombo->currentData().toInt();
            auto& s = AppSettings::instance();
            s.setValue("AudioDeviceBufferMs", QString::number(val));
            s.save();
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [this, val]() {
                    m_audio->setRxDeviceBufferMs(val);
                }, Qt::QueuedConnection);
            }
        });
        devRow->addWidget(devLabel);
        devRow->addWidget(devCombo);
        devRow->addWidget(devUnit);
        devRow->addWidget(devHint);
        devRow->addStretch(1);
        pcLayout->addLayout(devRow);
    }
#endif

    vbox->addWidget(pcGroup);

    // ── Recording ───────────────────────────────────────────────────────
    {
        auto* recGroup = new QGroupBox("Recording");
        auto* recLayout = new QVBoxLayout(recGroup);

        auto& settings = AppSettings::instance();

        // Mode: Radio Side vs Client Side
        auto* modeRow = new QHBoxLayout;
        auto* modeLabel = new QLabel("Record Mode:");
        applyLabelStyle(modeLabel);
        modeLabel->setFixedWidth(90);
        modeRow->addWidget(modeLabel);


        auto* radioSideBtn = new QPushButton("Radio Side");
        radioSideBtn->setCheckable(true);
        setButtonRole(radioSideBtn, ButtonRole::Select);
        auto* clientSideBtn = new QPushButton("Client Side");
        clientSideBtn->setCheckable(true);
        setButtonRole(clientSideBtn, ButtonRole::Select);

        // A connected radio with no command plane has no radio-side recorder, so
        // Client Side is in effect there (recordsOnClient()). Shown, never
        // written: the saved choice returns on the next radio that has one.
        // By hand, not ControlAvailabilityRegistry: command-plane reachability
        // is not in RadioCapabilities.
        const auto applyRecordingModeAvailability = [this, radioSideBtn, clientSideBtn]() {
            const bool radioSideAvailable =
                !m_model->isConnected() || m_model->radioSideRecordingReachable();
            const bool clientSide = !radioSideAvailable
                || AppSettings::instance().value("RecordingMode", "Client").toString()
                       == "Client";
            radioSideBtn->setEnabled(radioSideAvailable);
            radioSideBtn->setChecked(!clientSide);
            clientSideBtn->setChecked(clientSide);
            const QString why = radioSideAvailable
                ? QString()
                : tr("Unavailable: this radio can't record on its own side. "
                     "Recordings go to this computer.");
            radioSideBtn->setToolTip(why);
            radioSideBtn->setAccessibleDescription(why);
        };
        applyRecordingModeAvailability();
        connect(m_model, &RadioModel::connectionStateChanged, radioSideBtn,
                applyRecordingModeAvailability);

        connect(radioSideBtn, &QPushButton::clicked, this, [radioSideBtn, clientSideBtn]() {
            QSignalBlocker b(clientSideBtn);
            radioSideBtn->setChecked(true);
            clientSideBtn->setChecked(false);
            auto& s = AppSettings::instance();
            s.setValue("RecordingMode", "Radio");
            s.save();
        });
        connect(clientSideBtn, &QPushButton::clicked, this, [radioSideBtn, clientSideBtn]() {
            QSignalBlocker b(radioSideBtn);
            clientSideBtn->setChecked(true);
            radioSideBtn->setChecked(false);
            // Already in effect while Radio Side is dimmed; saving would erase
            // the Radio Side choice the next capable radio restores.
            if (!radioSideBtn->isEnabled())
                return;
            auto& s = AppSettings::instance();
            s.setValue("RecordingMode", "Client");
            s.save();
        });

        modeRow->addWidget(radioSideBtn);
        modeRow->addWidget(clientSideBtn);
        modeRow->addStretch();
        // ANAN-100D port: "Record Mode" (Radio Side / Client Side) removed
        // (operator, 31.10): this radio has no radio-side recorder, so
        // recordings always go to this computer.
        auto* modeHidden = new QWidget(recGroup);
        modeHidden->hide();
        modeHidden->setLayout(modeRow);

        // Recording directory (client-side only)
        auto* dirRow = new QHBoxLayout;
        auto* dirLabel = new QLabel("Save to:");
        applyLabelStyle(dirLabel);
        dirLabel->setFixedWidth(90);
        auto* dirEdit = new QLineEdit;
        dirEdit->setText(settings.value("QsoRecordingDir",
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
            + "/AetherSDR/Recordings").toString());
        auto* browseBtn = new QPushButton("...");
        browseBtn->setFixedWidth(30);
        setButtonRole(browseBtn, ButtonRole::Select);
        connect(browseBtn, &QPushButton::clicked, this, [this, dirEdit]() {
            const QPointer<RadioSetupDialog> self(this);
            const QPointer<QLineEdit> dirEditGuard(dirEdit);
            QString dir = QFileDialog::getExistingDirectory(this, "Select Recording Directory",
                                                            dirEdit->text());
            if (self && dirEditGuard && !dir.isEmpty()) {
                dirEditGuard->setText(dir);
                auto& s = AppSettings::instance();
                s.setValue("QsoRecordingDir", dir);
                s.save();
            }
        });
        connect(dirEdit, &QLineEdit::editingFinished, this, [dirEdit]() {
            auto& s = AppSettings::instance();
            s.setValue("QsoRecordingDir", dirEdit->text());
            s.save();
        });
        dirRow->addWidget(dirLabel);
        dirRow->addWidget(dirEdit, 1);
        dirRow->addWidget(browseBtn);
        recLayout->addLayout(dirRow);

        // Auto-record on TX
        auto* autoRow = new QHBoxLayout;
        auto* autoCheck = new QCheckBox("Auto-record on TX");
        autoCheck->setChecked(settings.value("QsoRecordingAutoRecord", "False").toString() == "True");
        connect(autoCheck, &QCheckBox::toggled, this, [](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("QsoRecordingAutoRecord", on ? "True" : "False");
            s.save();
        });
        autoRow->addWidget(autoCheck);

        // Idle timeout
        auto* timeoutLabel = new QLabel("Idle timeout:");
        setTone(timeoutLabel, Tone::Hint);
        auto* timeoutSpin = new QSpinBox;
        timeoutSpin->setRange(10, 3600);
        timeoutSpin->setSuffix(" sec");
        timeoutSpin->setValue(settings.value("QsoRecordingIdleTimeout", "120").toInt());
        connect(timeoutSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [](int v) {
            auto& s = AppSettings::instance();
            s.setValue("QsoRecordingIdleTimeout", QString::number(v));
            s.save();
        });
        autoRow->addStretch();
        autoRow->addWidget(timeoutLabel);
        autoRow->addWidget(timeoutSpin);
        recLayout->addLayout(autoRow);

        vbox->addWidget(recGroup);
    }

    vbox->addStretch(1);
    return page;
}

// ── Filters tab ─────────────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildFiltersTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }


    // Filter sharpness sliders — taller groove + wider handle than the
    // canonical slider for the radio-setup dialog's heavier visual style.
    // Sizes kept site-local (deliberate emphasis); colours routed through
    // color.slider.* so live theme switching works and per-applet
    // overrides could retint these in future without per-call-site work.

    // Filter Options group
    {
        auto* group = new QGroupBox("Filter Options");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(8);
        // The sliders take the width; the two headings sit at their ends.
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(2, 1);

        // Column headers
        auto* lowLbl = new QLabel("Low Latency");
        applyLabelStyle(lowLbl);
        // Over the slider's two ends, which they name.
        lowLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        grid->addWidget(lowLbl, 0, 1);
        auto* sharpLbl = new QLabel("Sharp Filters");
        applyLabelStyle(sharpLbl);
        sharpLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(sharpLbl, 0, 2);

        struct FilterRow {
            const char* label;
            SharpnessMode mode;
            int level;
            bool autoOn;
        };
        FilterRow rows[] = {
            {"Voice:", SharpnessMode::Voice, m_model->filterSharpnessVoice(), m_model->filterSharpnessVoiceAuto()},
            {"CW:", SharpnessMode::Cw, m_model->filterSharpnessCw(), m_model->filterSharpnessCwAuto()},
            {"Digital:", SharpnessMode::Digital, m_model->filterSharpnessDigital(), m_model->filterSharpnessDigitalAuto()},
        };
        // ANAN fork build 1065: on the openHPSDR backend the page sets the
        // receive filter's length (Hl2Backend::requestRadioSetup) -- Voice and
        // CW from the saved settings; the digital modes (DIGU / DIGL: FTX,
        // WSJT-X, FreeDV, RADE) and DRM keep the fixed filter, so their row
        // and the low-latency box are shown but not offered.
        const bool ananFilters = declaresHl2Extension();
        // Build 1071 (operator, 15.12: "Auto becomes Default; pressed, it sets
        // the sliders to 1, 1, 3"): no Auto state any more -- the slider is
        // always the length; an Auto saved by 1065..1070 reads as the default
        // position (the same lengths Auto ran).
        // Build 1093 (operator, 17.12): Voice TX defaults to position 1 like
        // the other two.
        const int ananDefaults[3] = {1, 1, 1};
        if (ananFilters) {
            auto& s = AppSettings::instance();
            const auto level = [&s](const char* levelKey, const char* autoKey, int def) {
                return s.value(autoKey, "True").toString() == "True"
                    ? def : std::clamp(s.value(levelKey, QString::number(def)).toInt(), 0, 3);
            };
            rows[0].level = level("AnanRxFilterVoiceLevel", "AnanRxFilterVoiceAuto", ananDefaults[0]);
            rows[1].level = level("AnanRxFilterCwLevel", "AnanRxFilterCwAuto", ananDefaults[1]);
            // Build 1069: the third row is the transmit voice filter.
            rows[2].label = "Voice TX:";
            rows[2].level = level("AnanTxFilterVoiceLevel", "AnanTxFilterVoiceAuto", ananDefaults[2]);
            for (auto& r : rows)
                r.autoOn = false;
        }
        const QString ananLevelTip = QStringLiteral(
            "Receive filter length: 1024 / 2048 / 4096 / 8192 taps (11 / 21 / 43 / 85 ms) "
            "from Low Latency to Sharp; with a notch at least 4096. Default: 2048.");
        const QString ananTxTip = QStringLiteral(
            "Transmit filter length for voice (SSB, AM, FM): 2048 / 4096 / 8192 / 16384 taps "
            "(5 / 11 / 21 / 43 ms) from Low Latency to Sharp. Default: 4096. "
            "Digital modes (FTX, FreeDV, RADE) keep the fixed transmit filter.");

        for (int i = 0; i < 3; ++i) {
            auto& r = rows[i];
            int row = i + 1;

            auto* lbl = new QLabel(r.label);
            applyLabelStyle(lbl);
            grid->addWidget(lbl, row, 0);

            auto* slider = new GuardedSlider(Qt::Horizontal);
            slider->setRange(0, 3);
            slider->setValue(r.level);
            slider->setEnabled(!r.autoOn);
            grid->addWidget(slider, row, 1, 1, 2);

            auto* autoBtn = new QPushButton(ananFilters ? "Default" : "Auto");   // build 1071
            autoBtn->setCheckable(!ananFilters);
            autoBtn->setChecked(r.autoOn);
            setButtonRole(autoBtn, ButtonRole::Select);
            grid->addWidget(autoBtn, row, 3);
            if (ananFilters) {   // build 1065
                if (r.mode == SharpnessMode::Digital) {   // build 1069: Voice TX
                    lbl->setToolTip(ananTxTip);
                    slider->setToolTip(ananTxTip);
                    autoBtn->setToolTip(ananTxTip);
                } else {
                    slider->setToolTip(ananLevelTip);
                    autoBtn->setToolTip(ananLevelTip);
                }
            }

            const SharpnessMode mode = r.mode;
            connect(slider, &QSlider::valueChanged, this, [this, mode](int v) {
                m_model->requestRadioSetup({SetupField::SharpnessLevel, SharpnessLevel{mode, v}});
            });
            if (ananFilters) {
                // Build 1071: Default puts the slider to its default position
                // and sends it once (also when it is there already).
                const int def = ananDefaults[i];
                connect(autoBtn, &QPushButton::clicked, this, [this, slider, mode, def]() {
                    {
                        QSignalBlocker block(slider);
                        slider->setValue(def);
                    }
                    m_model->requestRadioSetup({SetupField::SharpnessLevel, SharpnessLevel{mode, def}});
                });
                continue;
            }
            connect(autoBtn, &QPushButton::toggled, this, [this, slider, mode](bool on) {
                slider->setEnabled(!on);
                m_model->requestRadioSetup({SetupField::SharpnessAuto, SharpnessAuto{mode, on}});
            });
        }

        // Low Latency Digital checkbox: a filter option, in its group
        // rather than a box of its own with no title.
        // ANAN fork build 1071 (operator, 15.12): not on the openHPSDR
        // backend (the digital modes keep the fixed filter).
        if (!ananFilters) {
            auto* chk = new QCheckBox("Use Low Latency Filters for Digital Modes");
            chk->setChecked(m_model->lowLatencyDigital());
            connect(chk, &QCheckBox::toggled, this, [this](bool on) {
                m_model->requestRadioSetup({SetupField::LowLatencyDigital, on});
            });
            grid->addWidget(chk, 4, 0, 1, 4);
        }

        vbox->addWidget(group);
    }

    vbox->addStretch(1);
    return page;
}
QWidget* RadioSetupDialog::buildXvtrTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }

    // Sub-tabs: one per XVTR + a "+" tab to add new
    auto* xvtrTabs = new QTabWidget;

    auto buildXvtrPage = [this, xvtrTabs](int idx, const RadioModel::XvtrInfo& x) {
        const RadioControlSession session = m_model->controlSession();
        const auto submit = [this, session](const TransverterRequest& request) {
            return m_model->requestTransverter(request, nullptr, {}, session);
        };
        auto* pg = new QWidget;
        pg->setProperty("transverterId", idx);
        auto* grid = new QGridLayout(pg);
        grid->setSpacing(6);

        auto addField = [&](int row, int col, const QString& label, const QString& value,
                             bool editable = true) -> QLineEdit* {
            auto* lbl = new QLabel(label);
            applyLabelStyle(lbl);
            grid->addWidget(lbl, row, col * 2);
            auto* edit = new QLineEdit(value);
            edit->setFixedWidth(100);
            edit->setReadOnly(!editable);
            grid->addWidget(edit, row, col * 2 + 1);
            return edit;
        };

        auto* nameEdit   = addField(0, 0, "Name:", x.name);
        // Build 358: four characters is the FlexRadio's limit; the band button
        // (48 px, 11 px bold) holds six, and on an openHPSDR radio the name
        // lives in the program.
        const bool longName = m_model->backendDeclaresExtension(QStringLiteral("hl2"));
        nameEdit->setMaxLength(longName ? 6 : 4);
        nameEdit->setAccessibleDescription(longName
            ? QStringLiteral("Transverter name, up to six characters.")
            : QStringLiteral("Transverter name, up to four characters."));
        auto* validLbl   = new QLabel(x.isValid ? "Valid" : "Invalid");
        setTone(validLbl, x.isValid ? Tone::Ok : Tone::Error);
        grid->addWidget(validLbl, 0, 3);

        // ANAN fork build 357 (operators: "the transverter settings are not
        // transparent"). On an openHPSDR radio the page is the program's own
        // (anan/AnanXvtr.h), so it can say what it needs: the LO can be typed
        // (a transverter is labelled with its IF and its oscillator, not with
        // an RF frequency), the LO error is in Hz, Valid / Invalid follows
        // every entry and gives its reason, and Max Power is a ceiling in
        // percent that the transmitter really obeys.
        const bool isAnan = m_model->backendDeclaresExtension(QStringLiteral("hl2"));
        const int freqDecimals = isAnan ? 6 : 3;
        auto* rfEdit     = addField(1, 0, "RF Freq (MHz):", QString::number(x.rfFreq, 'f', freqDecimals));
        auto* ifEdit     = addField(1, 1, "IF Freq (MHz):", QString::number(x.ifFreq, 'f', freqDecimals));
        auto* loEdit     = addField(2, 0, "LO Freq (MHz):",
                                    QString::number(x.rfFreq - x.ifFreq, 'f', freqDecimals), isAnan);
        auto* errEdit    = isAnan
            ? addField(2, 1, "LO Error (Hz):", QString::number(x.loError * 1.0e6, 'f', 1))
            : addField(2, 1, "LO Error (MHz):", QString::number(x.loError, 'f', 6));
        auto* rxGainEdit = addField(3, 0, "RX Gain (dB):", QString::number(x.rxGain, 'f', 1));
        auto* hintLbl = new QLabel;
        applyLabelStyle(hintLbl);
        hintLbl->setWordWrap(true);
        grid->addWidget(hintLbl, 5, 0, 1, 4);
        if (isAnan) {
            rfEdit->setToolTip(tr("A frequency on the transverter's band. With the IF it gives the "
                                  "oscillator: LO = RF - IF. Either type RF and IF, or IF and LO."));
            ifEdit->setToolTip(tr("The frequency the radio itself works on while the transverter is on "
                                  "the RF frequency. Must be inside the radio's own range."));
            loEdit->setToolTip(tr("The transverter's oscillator. Typing it sets RF = LO + IF."));
            errEdit->setToolTip(tr("How far the transverter's oscillator really is from the LO shown, in Hz. "
                                   "Positive when it is higher: a signal of known frequency then reads low "
                                   "by that much before the correction."));
            rxGainEdit->setToolTip(tr("The transverter's gain from its antenna socket to the radio's input "
                                      "(negative for a loss). Taken off the S-meter, the panadapter trace "
                                      "and the noise and AGC lines, so they read the level at the "
                                      "transverter's antenna."));
        }
        // The radio's own coverage (Hl2Backend: 10 kHz - 55 MHz on an ANAN).
        constexpr double kAnanMinMhz = 0.01;
        constexpr double kAnanMaxMhz = 55.0;
        auto refreshValid = [this, isAnan, idx, validLbl, hintLbl, rfEdit, ifEdit] {
            if (!isAnan) {
                const auto it = m_model->xvtrList().constFind(idx);
                if (it == m_model->xvtrList().constEnd()) { return; }
                validLbl->setText(it.value().isValid ? "Valid" : "Invalid");
                setTone(validLbl, it.value().isValid ? Tone::Ok : Tone::Error);
                return;
            }
            const double rf = rfEdit->text().toDouble();
            const double ifF = ifEdit->text().toDouble();
            QString why;
            if (rf <= 0.0 || ifF <= 0.0)
                why = tr("Enter the IF and either the RF frequency or the LO.");
            else if (ifF < kAnanMinMhz || ifF > kAnanMaxMhz)
                why = tr("The IF must be inside the radio's own range, %1 - %2 MHz.")
                          .arg(kAnanMinMhz, 0, 'f', 2).arg(kAnanMaxMhz, 0, 'f', 0);
            else if (rf <= kAnanMaxMhz)
                why = tr("The RF frequency must be above %1 MHz: below that the radio tunes by itself "
                         "and no transverter is used.").arg(kAnanMaxMhz, 0, 'f', 0);
            const bool ok = why.isEmpty();
            validLbl->setText(ok ? "Valid" : "Invalid");
            setTone(validLbl, ok ? Tone::Ok : Tone::Error);
            const double lo = rf - ifF;
            hintLbl->setText(ok ? tr("Used for %1 - %2 MHz (the radio then works on %3 - %4 MHz).")
                                      .arg(lo + kAnanMinMhz, 0, 'f', 3).arg(lo + kAnanMaxMhz, 0, 'f', 3)
                                      .arg(kAnanMinMhz, 0, 'f', 2).arg(kAnanMaxMhz, 0, 'f', 0)
                                : why);
        };
        refreshValid();
        // Which of RF and LO the operator typed last: an IF entry keeps that one.
        auto loTyped = std::make_shared<bool>(false);

        // RX Only toggle
        auto* rxOnlyLbl = new QLabel("RX Only:");
        applyLabelStyle(rxOnlyLbl);
        grid->addWidget(rxOnlyLbl, 3, 2);
        auto* rxOnlyBtn = new QPushButton(x.rxOnly ? "Enabled" : "Disabled");
        rxOnlyBtn->setCheckable(true);
        rxOnlyBtn->setChecked(x.rxOnly);
        connect(rxOnlyBtn, &QPushButton::toggled, this, [submit, idx, rxOnlyBtn](bool on) {
            rxOnlyBtn->setText(on ? "Enabled" : "Disabled");
            submit({idx, XvtrField::RxOnly, on});
        });
        grid->addWidget(rxOnlyBtn, 3, 3);

        // ANAN fork build 637: Thetis's "Disable PA" per transverter.
        if (isAnan) {
            auto* disablePaBox = new QCheckBox(tr("Disable PA (transmit through the XVTR port)"));
            disablePaBox->setChecked(x.disablePa);
            disablePaBox->setToolTip(tr("Transmitting through this transverter, the radio's power "
                                        "amplifier is switched off and the transverter T/R relay on: "
                                        "the low-level drive goes to the radio's XVTR port. Leave it off "
                                        "when the transverter takes its drive from an antenna socket."));
            connect(disablePaBox, &QCheckBox::toggled, this, [submit, idx](bool on) {
                submit({idx, XvtrField::DisablePa, on});
            });
            grid->addWidget(disablePaBox, 6, 0, 1, 4);
        }

        auto* maxPwrEdit = addField(4, 0, isAnan ? "Max Power (%):" : "Max Power (dBm):",
                                    QString::number(x.maxPower, 'f', 1));
        if (isAnan) {
            maxPwrEdit->setToolTip(tr("The most the RF Power and Tune sliders give while transmitting through "
                                      "this transverter, in percent of the full calibrated power (100 = no "
                                      "limit). The sliders keep their position; the output stops rising here."));
        }

        // Remove button
        auto* removeBtn = new QPushButton("Remove");
        setButtonRole(removeBtn, ButtonRole::Danger);
        connect(removeBtn, &QPushButton::clicked, pg, [submit, idx, xvtrTabs, pg] {
            if (submit({idx, XvtrField::Remove, std::monostate{}})
                == ReceiveDispatch::Unsupported) { return; }
            int tabIdx = xvtrTabs->indexOf(pg);
            if (tabIdx >= 0) xvtrTabs->removeTab(tabIdx);
        });
        grid->addWidget(removeBtn, 4, 3);

        auto maxPowerRange = [this, ifEdit] {
            return XvtrPolicy::maxPowerRangeFor(ifEdit->text().toDouble(), m_model->model());
        };
        auto* maxPwrValidator = new QDoubleValidator(maxPwrEdit);
        maxPwrValidator->setDecimals(2);
        maxPwrValidator->setNotation(QDoubleValidator::StandardNotation);
        auto updateMaxPowerValidator = [maxPwrValidator, maxPowerRange, isAnan] {
            if (isAnan) {
                maxPwrValidator->setRange(0.0, 100.0, 2);
                return;
            }
            const XvtrPolicy::MaxPowerRange range = maxPowerRange();
            maxPwrValidator->setRange(range.minimumDbm, range.maximumDbm, 2);
        };
        updateMaxPowerValidator();
        maxPwrEdit->setValidator(maxPwrValidator);
        auto submitMaxPower = [this, submit, maxPwrEdit, ifEdit, idx, isAnan](bool sendWhenUnchanged) {
            bool ok = false;
            const double requested = maxPwrEdit->text().toDouble(&ok);
            if (!ok) {
                return;
            }
            if (isAnan) {   // a percentage, independent of the IF
                if (!sendWhenUnchanged) { return; }
                const double pct = std::clamp(requested, 0.0, 100.0);
                maxPwrEdit->setText(QString::number(pct, 'f', 1));
                submit({idx, XvtrField::MaximumPowerDbm, pct, 0.0});
                return;
            }
            bool validIf = false;
            const double ifMhz = ifEdit->text().toDouble(&validIf);
            if (!validIf) { return; }

            const double clamped = XvtrPolicy::clampMaxPowerDbm(
                requested, ifMhz, m_model->model());
            maxPwrEdit->setText(QString::number(clamped, 'f', 2));
            if (!sendWhenUnchanged && qFuzzyCompare(requested + 1.0, clamped + 1.0)) {
                return;
            }

            submit({idx, XvtrField::MaximumPowerDbm, clamped, ifMhz});
        };

        // Wire editable fields
        connect(nameEdit, &QLineEdit::editingFinished, this, [submit, nameEdit, idx] {
            submit({idx, XvtrField::Name, nameEdit->text()});
        });
        auto updateLo = [rfEdit, ifEdit, loEdit, freqDecimals] {
            double rf = rfEdit->text().toDouble();
            double ifF = ifEdit->text().toDouble();
            loEdit->setText(QString::number(rf - ifF, 'f', freqDecimals));
        };
        // Other backends answer with a status; the label follows it shortly after.
        auto validSoon = [this, pg, refreshValid, isAnan] {
            refreshValid();
            if (!isAnan) { QTimer::singleShot(400, pg, refreshValid); }
        };
        connect(rfEdit, &QLineEdit::editingFinished, this,
                [submit, rfEdit, idx, updateLo, validSoon, loTyped] {
            bool valid = false;
            const double mhz = rfEdit->text().toDouble(&valid);
            if (valid) {
                submit({idx, XvtrField::RfFrequencyMhz, mhz});
                *loTyped = false;
            }
            updateLo();
            validSoon();
        });
        // Build 357: LO typed -> RF = LO + IF (the stored pair stays RF / IF).
        connect(loEdit, &QLineEdit::editingFinished, this,
                [submit, rfEdit, ifEdit, loEdit, idx, validSoon, loTyped, freqDecimals, isAnan] {
            if (!isAnan || !loEdit->isModified()) { return; }   // focus passing through is not an entry
            loEdit->setModified(false);
            bool valid = false;
            const double lo = loEdit->text().toDouble(&valid);
            if (!valid) { return; }
            *loTyped = true;
            const double rf = lo + ifEdit->text().toDouble();
            rfEdit->setText(QString::number(rf, 'f', freqDecimals));
            submit({idx, XvtrField::RfFrequencyMhz, rf});
            validSoon();
        });
        connect(ifEdit, &QLineEdit::editingFinished, this,
                [submit, rfEdit, ifEdit, loEdit, idx, updateLo, updateMaxPowerValidator, submitMaxPower,
                 validSoon, loTyped, freqDecimals] {
            bool valid = false;
            const double mhz = ifEdit->text().toDouble(&valid);
            if (!valid || submit({idx, XvtrField::IfFrequencyMhz, mhz})
                == ReceiveDispatch::Unsupported) { return; }
            if (*loTyped) {   // the oscillator was given: the RF follows the new IF
                const double rf = loEdit->text().toDouble() + mhz;
                rfEdit->setText(QString::number(rf, 'f', freqDecimals));
                submit({idx, XvtrField::RfFrequencyMhz, rf});
            } else {
                updateLo();
            }
            updateMaxPowerValidator();
            submitMaxPower(false);
            validSoon();
        });
        connect(errEdit, &QLineEdit::editingFinished, this, [submit, errEdit, idx, isAnan] {
            bool valid = false;
            const double v = errEdit->text().toDouble(&valid);
            if (valid) { submit({idx, XvtrField::LoErrorMhz, isAnan ? v / 1.0e6 : v}); }
        });
        connect(rxGainEdit, &QLineEdit::editingFinished, this, [submit, rxGainEdit, idx] {
            bool valid = false;
            const double db = rxGainEdit->text().toDouble(&valid);
            if (valid) { submit({idx, XvtrField::RxGainDb, db}); }
        });
        connect(maxPwrEdit, &QLineEdit::editingFinished, this, [submitMaxPower] {
            submitMaxPower(true);
        });

        return pg;
    };

    // Add existing XVTR pages
    const auto& xvtrs = m_model->xvtrList();
    for (auto it = xvtrs.constBegin(); it != xvtrs.constEnd(); ++it) {
        xvtrTabs->addTab(buildXvtrPage(it.key(), it.value()),
                          it.value().name.isEmpty() ? QString::number(it.key()) : it.value().name);
    }

    // "+" tab to add new
    auto* addPage = new QWidget;
    auto* addVb = new QVBoxLayout(addPage);
    auto* addBtn = new QPushButton("Create New Transverter");
    connect(addBtn, &QPushButton::clicked, this, [this, xvtrTabs, buildXvtrPage] {
        const RadioControlSession session = m_model->controlSession();
        const QPointer<RadioSetupDialog> dialog(this);
        const QPointer<QTabWidget> tabs(xvtrTabs);
        m_model->requestTransverter({-1, XvtrField::Create, std::monostate{}}, this,
            [dialog, tabs, buildXvtrPage, session](const RadioSetupReply& reply) {
                if (reply.kind != RadioSetupReply::Kind::Accepted || !dialog || !tabs) { return; }
                // Wait briefly for the radio's status update to arrive
                QTimer::singleShot(300, dialog, [dialog, tabs, buildXvtrPage, session] {
                    if (!dialog || !tabs || !dialog->m_model->controlSessionCurrent(session)) { return; }
                    // Find the newest XVTR that doesn't have a tab yet
                    const auto& xvtrs = dialog->m_model->xvtrList();
                    for (auto it = xvtrs.constBegin(); it != xvtrs.constEnd(); ++it) {
                        // Check if we already have a tab for this index
                        bool found = false;
                        for (int t = 0; t < tabs->count() - 1; ++t) {
                            if (tabs->widget(t)->property("transverterId").toInt() == it.key())
                                found = true;
                        }
                        if (!found) {
                            QString tabName = it.value().name.isEmpty()
                                ? QString("New") : it.value().name;
                            int insertIdx = tabs->count() - 1; // before "+"
                            tabs->insertTab(insertIdx,
                                buildXvtrPage(it.key(), it.value()), tabName);
                            tabs->setCurrentIndex(insertIdx);
                        }
                    }
                });
            });
    });
    addVb->addWidget(addBtn, 0, Qt::AlignCenter);
    addVb->addStretch(1);
    xvtrTabs->addTab(addPage, "+");

    vbox->addWidget(xvtrTabs);
    vbox->addStretch(1);
    return page;
}

QWidget* RadioSetupDialog::buildAntennaNamesTab()
{
    // ANAN-100D port: the three Alex antenna ports, named by the operator.
    // Stored as "AnanAntName1..3" (one radio, client-side, available before a
    // connect -- the Flex alias store is keyed by a serial that does not
    // exist until the radio answers). The names appear on the ANT1-3 buttons
    // of the panadapter ANT panel (RX ANT / TX ANT rows), full name in the
    // tooltip. Commands to the radio still use the port number.
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    auto* group = new QGroupBox("Antenna Names");
    auto* grid = new QGridLayout(group);
    grid->setContentsMargins(8, 6, 8, 6);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(4);
    grid->setColumnStretch(3, 1);

    auto addHeader = [grid](const QString& text, int col) {
        auto* lbl = new QLabel(text);
        setTone(lbl, Tone::Heading);
        grid->addWidget(lbl, 0, col);
    };
    addHeader("Port", 0);
    addHeader("Custom Name", 1);

    constexpr int kMaxNameChars = 8;   // what an ANT button in the panel can show
    for (int a = 0; a < 3; ++a) {
        const QString token = QStringLiteral("ANT%1").arg(a + 1);
        const QString key = QStringLiteral("AnanAntName%1").arg(a + 1);
        auto* port = makeValueLabel(token);
        grid->addWidget(port, a + 1, 0);

        auto* edit = new QLineEdit(AppSettings::instance().value(key, QString()).toString());
        edit->setMaxLength(kMaxNameChars);
        edit->setPlaceholderText(token);
        edit->setFixedWidth(120);
        edit->setToolTip(QStringLiteral("Shown on the %1 button of the panadapter ANT panel "
                                        "(up to %2 characters). Empty = %1.")
                             .arg(token).arg(kMaxNameChars));
        grid->addWidget(edit, a + 1, 1);

        auto* clearBtn = new QPushButton("Clear");
        grid->addWidget(clearBtn, a + 1, 2);

        auto store = [this, key](const QString& text) {
            auto& st = AppSettings::instance();
            const QString name = text.trimmed();
            if (name == st.value(key, QString()).toString())
                return;
            st.setValue(key, name);
            st.save();
            // The ANT panels listen to this (SpectrumOverlayMenu).
            emit m_model->antennaAliasesChanged();
        };
        connect(edit, &QLineEdit::editingFinished, this, [edit, store] { store(edit->text()); });
        connect(clearBtn, &QPushButton::clicked, this, [edit, store] {
            edit->clear();
            store(QString());
        });
    }

    auto* hint = new QLabel("Names appear on the ANT1-ANT3 buttons of the panadapter "
                            "ANT panel, for both RX ANT and TX ANT.");
    setTone(hint, Tone::Hint);
    hint->setWordWrap(true);
    grid->addWidget(hint, 4, 0, 1, 4);

    vbox->addWidget(group, 0);
    vbox->addStretch(1);
    return page;
}

// APD tab (External Adaptive Pre-Distortion): per-TX-antenna sample port for
// APD adaptation. INTERNAL samples inside the radio; RX_A/RX_B/XVTA/XVTB take a
// coupled feedback signal, needed with an external linear. Hidden until the
// radio reports `apd configurable=1` (FLEX-8x00 on SmartSDR 4.2.18+).

QWidget* RadioSetupDialog::buildApdTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);

    // Model header — matches other tabs (e.g. Filters, TX)
    {
        auto* hdr = new QHBoxLayout;
        hdr->addStretch(1);
        auto* modelLbl = new QLabel(m_model->model());
        setTone(modelLbl, Tone::Title);
        hdr->addWidget(modelLbl);
        vbox->addLayout(hdr);
    }

    auto& tx = m_model->transmitModel();

    // External Sampler group — 2-column grid: ANT1/XVTA on the top row,
    // ANT2/XVTB on the bottom row, then the Reset button on its own row.
    {
        auto* group = new QGroupBox("External Sampler (per TX ANT)");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(8);

        // Row, col-pair, antenna name → builds label + combo, hooks signals.
        auto buildRow = [&](int row, int colBase, const QString& ant) {
            auto* lbl = new QLabel(ant + ":");
            applyLabelStyle(lbl);
            grid->addWidget(lbl, row, colBase);

            auto* combo = new QComboBox;
            const auto s = tx.apdSampler(ant);
            combo->addItems(s.available);
            combo->setCurrentText(s.selected);
            AetherSDR::applyComboStyle(combo);
            grid->addWidget(combo, row, colBase + 1);

            m_apdSamplerCombos.insert(ant, combo);

            connect(combo, &QComboBox::currentTextChanged, this,
                    [this, ant](const QString& port) {
                if (port.isEmpty()) return;
                m_model->transmitModel().setApdSamplerPort(ant, port);
            });
        };

        buildRow(0, 0, "ANT1");
        buildRow(0, 2, "XVTA");
        buildRow(1, 0, "ANT2");
        buildRow(1, 2, "XVTB");

        // Equalizer Reset button (row 2) — clears all per-antenna training.
        auto* resetLbl = new QLabel("Equalizer Reset:");
        applyLabelStyle(resetLbl);
        grid->addWidget(resetLbl, 2, 0);

        auto* resetBtn = new QPushButton("Reset");
        connect(resetBtn, &QPushButton::clicked, this, [this] {
            m_model->transmitModel().resetApdEqualizer();
        });
        grid->addWidget(resetBtn, 2, 1, Qt::AlignLeft);

        vbox->addWidget(group);
    }

    // Live updates: when sampler status arrives later (e.g. ANT changes,
    // first-connection populate), refresh the relevant combo's options
    // without firing change-signals back to the radio.
    connect(&tx, &TransmitModel::apdSamplerChanged, this,
            &RadioSetupDialog::refreshApdSamplerCombo);

    vbox->addStretch(1);
    return page;
}

void RadioSetupDialog::refreshApdSamplerCombo(const QString& txAnt)
{
    auto* combo = m_apdSamplerCombos.value(txAnt);
    if (!combo) return;

    const auto s = m_model->transmitModel().apdSampler(txAnt);
    QSignalBlocker b(combo);
    combo->clear();
    combo->addItems(s.available);
    combo->setCurrentText(s.selected);
}

// ── USB Cables tab ───────────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildUsbCablesTab()
{
    auto* page = new QWidget;
    auto* hbox = new QHBoxLayout(page);
    hbox->setSpacing(6);

    auto* cableModel = &m_model->usbCableModel();

    // Style constants
    // Token template (applied via applyStyleSheet) so the indicator is visible
    // in dark mode, matching the other checkboxes in this dialog. #c8d8e8 is
    // exactly {{color.text.primary}}, so the text colour is unchanged (#4012).

    // ── Left: cable list ────────────────────────────────────────────────
    auto* listGroup = new QGroupBox("Cables");
    listGroup->setFixedWidth(180);
    auto* listLayout = new QVBoxLayout(listGroup);

    auto* cableList = new QListWidget;
    listLayout->addWidget(cableList);
    hbox->addWidget(listGroup);

    // ── Right: stacked property panels ──────────────────────────────────
    auto* stack = new QStackedWidget;

    // Page 0: No cable selected
    {
        auto* empty = new QWidget;
        auto* emptyLayout = new QVBoxLayout(empty);
        auto* lbl = new QLabel("No USB cables detected.\n\nPlug a USB-serial adapter\n"
                               "into the radio's rear USB port.");
        lbl->setAlignment(Qt::AlignCenter);
        setTone(lbl, Tone::Hint);
        emptyLayout->addWidget(lbl);
        stack->addWidget(empty);  // index 0
    }

    // Helper: create source combo (shared across CAT, BCD, Bit)
    auto makeSourceCombo = []() {
        // GuardedComboBox: this combo lives in the scroll-wrapped USB Cables
        // tab and sends a destructive `source=` set on change, so a stray
        // wheel-scroll must not silently re-route a live cable's source.
        auto* combo = new GuardedComboBox;
        combo->addItems({"None", "TX Pan", "TX Slice", "Active Slice",
                         "TX Ant", "RX Ant", "Ordinal Slice"});
        combo->setAccessibleName("Cable source");
        combo->setAccessibleDescription(
            "Signal source routed to this cable");
        return combo;
    };
    // Map source display name → protocol value
    auto sourceToProto = [](const QString& display) -> QString {
        if (display == "TX Pan")        return "tx_pan";
        if (display == "TX Slice")      return "tx_slice";
        if (display == "Active Slice")  return "active_slice";
        if (display == "TX Ant")        return "tx_ant";
        if (display == "RX Ant")        return "rx_ant";
        if (display == "Ordinal Slice") return "ordinal_slice";
        return "None";
    };
    auto protoToSource = [](const QString& proto) -> int {
        if (proto == "tx_pan")        return 1;
        if (proto == "tx_slice")      return 2;
        if (proto == "active_slice")  return 3;
        if (proto == "tx_ant")        return 4;
        if (proto == "rx_ant")        return 5;
        if (proto == "ordinal_slice") return 6;
        return 0;  // None
    };

    struct SerialWidgets {
        QGroupBox* group{nullptr};
        QComboBox* speed{nullptr};
        QComboBox* data{nullptr};
        QComboBox* parity{nullptr};
        QComboBox* stop{nullptr};
        QComboBox* flow{nullptr};
    };

    // Cable Type combo: values match FlexLib's UsbCableType enum, listed here
    // in enum order as the single source of truth for the combo's item
    // order, the proto string sent on the wire, and the index recovered when
    // a status arrives — collapses what used to be three hand-synced lists
    // (combo item order, typeIndexToProto, protoToTypeIndex) into one.
    // "Invalid" is the unconfigured sentinel, not a menu entry. Selecting
    // BCD sends bare type=bcd; the existing bcdTypeCombo refines the specific
    // bcd/vbcd/bcd_vbcd sub-type afterward (matches FlexLib's own default-
    // then-refine behavior for this exact transition).
    struct CableTypeEntry { QString proto; QString label; };
    static const QVector<CableTypeEntry> kCableTypes = {
        {"cat",         "CAT"},
        {"bit",         "Bit"},
        {"bcd",         "BCD"},
        {"ldpa",        "LDPA"},
        {"passthrough", "Passthrough"},
    };
    // Helper: create Cable Type combo (shared across all pages). Guarded
    // against accidental wheel-scroll retyping a live cable (#570/#676-style
    // hazard — this combo's value change sends a destructive command).
    auto makeTypeCombo = []() {
        auto* combo = new GuardedComboBox;
        for (const auto& entry : kCableTypes) {
            combo->addItem(entry.label);
        }
        combo->setAccessibleName("Cable Type");
        combo->setAccessibleDescription(
            "Selects this cable's protocol type: CAT, Bit, BCD, LDPA, or Passthrough");
        return combo;
    };
    auto typeIndexToProto = [](int idx) -> QString {
        if (idx >= 0 && idx < kCableTypes.size()) {
            return kCableTypes[idx].proto;
        }
        return kCableTypes[0].proto;  // default: CAT
    };
    auto protoToTypeIndex = [](const QString& proto) -> int {
        // bcd/vbcd/bcd_vbcd are one family in FlexLib's UsbCableType — collapse
        // before lookup so any of the three sub-types selects the BCD entry.
        const QString family = (proto == "vbcd" || proto == "bcd_vbcd") ? "bcd" : proto;
        for (int i = 0; i < kCableTypes.size(); ++i) {
            if (kCableTypes[i].proto == family) {
                return i;
            }
        }
        return -1;  // invalid / unrecognized — leave the combo unset
    };

    // Helper: build the "Cable Settings" header group (Name/[Enabled]/Status/
    // Type) shared by all six cable pages. `includeEnabled` is false only for
    // the Unconfigured page, which has no enable state to toggle yet.
    struct CableHeaderWidgets {
        QGroupBox* group{nullptr};
        QLineEdit* nameEdit{nullptr};
        QCheckBox* enabledCheck{nullptr};  // nullptr when !includeEnabled
        QLabel*    statusLabel{nullptr};
        QComboBox* typeCombo{nullptr};
    };
    auto makeCableHeader = [makeTypeCombo](bool includeEnabled) -> CableHeaderWidgets {
        auto* group = new QGroupBox("Cable Settings");
        auto* hg = new QGridLayout(group);
        hg->setSpacing(4);

        int row = 0;
        hg->addWidget(new QLabel("Name:"), row, 0);
        auto* nameEdit = new QLineEdit;
        nameEdit->setAccessibleName("Cable name");
        hg->addWidget(nameEdit, row, 1);
        ++row;

        QCheckBox* enabledCheck = nullptr;
        if (includeEnabled) {
            enabledCheck = new QCheckBox("Enabled");
            hg->addWidget(enabledCheck, row, 0, 1, 2);
            ++row;
        }

        auto* statusLabel = new QLabel("Unplugged");
        setTone(statusLabel, Tone::Hint);
        hg->addWidget(new QLabel("Status:"), row, 0);
        hg->addWidget(statusLabel, row, 1);
        ++row;

        hg->addWidget(new QLabel("Type:"), row, 0);
        auto* typeCombo = makeTypeCombo();
        hg->addWidget(typeCombo, row, 1);

        return CableHeaderWidgets{group, nameEdit, enabledCheck, statusLabel, typeCombo};
    };

    // Serial of a cable being retyped, so cableAdded (see "Wire model signals"
    // below) reselects it after a type change rebuilds the entry
    // (UsbCableModel::applyStatus). Also cleared by a deferred 0 ms timer on
    // cableRemoved (a genuine retype's cableAdded runs first, synchronously) and
    // by a bounded timeout if the radio never echoes.
    auto pendingTypeChangeSn = std::make_shared<QString>();
    // Generation counter so the bounded timeout can't clear a *newer* pending.
    // Each send bumps the generation; the timer captures its own generation and
    // only clears if it's still current. Without this, retyping the same serial
    // twice within 5s would let the first timer clear the second retype's
    // pending (QTimer::singleShot is fire-and-forget and can't be cancelled),
    // reintroducing the stuck-panel bug on exactly the lossy radios the timeout
    // exists to protect.
    auto pendingTypeChangeGen = std::make_shared<quint64>(0);
    auto sendCableType = [cableModel, cableList, pendingTypeChangeSn,
                          pendingTypeChangeGen](const QString& proto) {
        auto* item = cableList->currentItem();
        if (!item) {
            return;
        }
        const QString sn = item->data(Qt::UserRole).toString();
        *pendingTypeChangeSn = sn;
        const quint64 gen = ++(*pendingTypeChangeGen);
        cableModel->requestSetting(sn, UsbField::Type, proto);
        QTimer::singleShot(5000, [pendingTypeChangeSn, pendingTypeChangeGen, gen]() {
            if (*pendingTypeChangeGen == gen) {
                pendingTypeChangeSn->clear();
            }
        });
    };
    // Wires a Cable Type combo's index changes to sendCableType — collapses
    // what used to be six copy-pasted connect() blocks into one call site.
    auto wireTypeCombo = [this, sendCableType, typeIndexToProto](QComboBox* combo) {
        connect(combo, &QComboBox::currentIndexChanged, this,
                [sendCableType, typeIndexToProto](int idx) {
            if (idx >= 0) {
                sendCableType(typeIndexToProto(idx));
            }
        });
    };

    // Helper: serial parameter group (shared by CAT and Passthrough)
    auto makeSerialGroup = [](const QString& title) -> SerialWidgets {
        auto* group = new QGroupBox(title);
        auto* grid = new QGridLayout(group);
        grid->setSpacing(4);

        auto* speedCombo = new QComboBox;
        for (int s : {300,600,1200,2400,4800,9600,14400,19200,38400,57600,115200,230400,460800,921600})
            speedCombo->addItem(QString::number(s));
        speedCombo->setCurrentText("9600");
        grid->addWidget(new QLabel("Speed:"), 0, 0);
        grid->addWidget(speedCombo, 0, 1);

        auto* dataCombo = new QComboBox;
        dataCombo->addItems({"7", "8"});
        dataCombo->setCurrentText("8");
        grid->addWidget(new QLabel("Data Bits:"), 1, 0);
        grid->addWidget(dataCombo, 1, 1);

        auto* parityCombo = new QComboBox;
        parityCombo->addItems({"none", "odd", "even", "mark", "space"});
        grid->addWidget(new QLabel("Parity:"), 2, 0);
        grid->addWidget(parityCombo, 2, 1);

        auto* stopCombo = new QComboBox;
        stopCombo->addItems({"1", "2"});
        grid->addWidget(new QLabel("Stop Bits:"), 3, 0);
        grid->addWidget(stopCombo, 3, 1);

        auto* flowCombo = new QComboBox;
        flowCombo->addItems({"none", "rts_cts", "dtr_dsr", "xon_xoff"});
        grid->addWidget(new QLabel("Flow:"), 4, 0);
        grid->addWidget(flowCombo, 4, 1);

        return SerialWidgets{group, speedCombo, dataCombo, parityCombo, stopCombo, flowCombo};
    };

    // Page 1: CAT cable
    QWidget* catPage;
    QLineEdit* catNameEdit;
    QCheckBox* catEnabledCheck;
    QLabel*    catStatusLabel;
    QComboBox* catSourceCombo;
    QCheckBox* catAutoReportCheck;
    SerialWidgets catSerialWidgets;
    QComboBox* catTypeCombo;
    {
        catPage = new QWidget;
        auto* vbox = new QVBoxLayout(catPage);
        vbox->setSpacing(6);

        // Common header
        auto catHeader = makeCableHeader(/*includeEnabled=*/true);
        catNameEdit = catHeader.nameEdit;
        catEnabledCheck = catHeader.enabledCheck;
        catStatusLabel = catHeader.statusLabel;
        catTypeCombo = catHeader.typeCombo;
        vbox->addWidget(catHeader.group);

        // Serial params
        catSerialWidgets = makeSerialGroup("Serial Parameters");
        vbox->addWidget(catSerialWidgets.group);

        // CAT source
        auto* srcGroup = new QGroupBox("CAT Source");
        auto* sg = new QGridLayout(srcGroup);
        sg->setSpacing(4);
        sg->addWidget(new QLabel("Source:"), 0, 0);
        catSourceCombo = makeSourceCombo();
        sg->addWidget(catSourceCombo, 0, 1);
        catAutoReportCheck = new QCheckBox("Auto Report");
        sg->addWidget(catAutoReportCheck, 1, 0, 1, 2);
        vbox->addWidget(srcGroup);

        vbox->addStretch();
        stack->addWidget(catPage);  // index 1
    }

    // Page 2: BCD cable
    QWidget* bcdPage;
    QLineEdit* bcdNameEdit;
    QCheckBox* bcdEnabledCheck;
    QLabel*    bcdStatusLabel;
    QComboBox* bcdSourceCombo;
    QComboBox* bcdTypeCombo;
    QComboBox* bcdPolarityCombo;
    QComboBox* bcdCableTypeCombo;
    {
        bcdPage = new QWidget;
        auto* vbox = new QVBoxLayout(bcdPage);
        vbox->setSpacing(6);

        auto bcdHeader = makeCableHeader(/*includeEnabled=*/true);
        bcdNameEdit = bcdHeader.nameEdit;
        bcdEnabledCheck = bcdHeader.enabledCheck;
        bcdStatusLabel = bcdHeader.statusLabel;
        bcdCableTypeCombo = bcdHeader.typeCombo;
        vbox->addWidget(bcdHeader.group);

        auto* bcdGroup = new QGroupBox("BCD Settings");
        auto* bg = new QGridLayout(bcdGroup);
        bg->setSpacing(4);
        bg->addWidget(new QLabel("BCD Type:"), 0, 0);
        // GuardedComboBox: scroll-wrapped tab + destructive `type=` on change.
        // NB this sub-type combo sends `type=` via sendBcdProp, which does NOT
        // arm pendingTypeChangeSn. That is correct only because
        // UsbCableModel::normalizeTypeFamily() collapses bcd/vbcd/bcd_vbcd to
        // one family, so a sub-type change updates in place (cableChanged) and
        // never triggers the remove+recreate path that would need a reselect.
        // If that invariant ever changes, route this through sendCableType.
        bcdTypeCombo = new GuardedComboBox;
        bcdTypeCombo->addItems({"HF (bcd)", "VHF (vbcd)", "HF+VHF (bcd_vbcd)"});
        bcdTypeCombo->setAccessibleName("BCD sub-type");
        bg->addWidget(bcdTypeCombo, 0, 1);
        bg->addWidget(new QLabel("Polarity:"), 1, 0);
        bcdPolarityCombo = new GuardedComboBox;  // destructive polarity= on change
        bcdPolarityCombo->addItems({"Active High", "Active Low"});
        bcdPolarityCombo->setAccessibleName("BCD polarity");
        bg->addWidget(bcdPolarityCombo, 1, 1);
        bg->addWidget(new QLabel("Source:"), 2, 0);
        bcdSourceCombo = makeSourceCombo();
        bg->addWidget(bcdSourceCombo, 2, 1);
        vbox->addWidget(bcdGroup);

        vbox->addStretch();
        stack->addWidget(bcdPage);  // index 2
    }

    // Page 3: Bit cable
    // Master-detail sub-view (Bit 0-7 list + one detail form), mirroring the
    // outer cable-list/stack pattern above — a flat 8-row grid can't fit
    // PTT-dependent/PTT-delay/TX-delay/freq-range/antenna-slice fields
    // without becoming unreadably cramped at this panel's width (#3607).
    QWidget* bitPage;
    QLineEdit* bitNameEdit;
    QCheckBox* bitEnabledCheck;
    QLabel*    bitStatusLabel;
    QListWidget* bitIndexList;
    struct BitWidgets {
        QCheckBox* enabled{nullptr};
        QComboBox* source{nullptr};
        QComboBox* sourceDetail{nullptr};
        QLabel*    sourceDetailLabel{nullptr};
        QComboBox* output{nullptr};
        QLineEdit* band{nullptr};
        QLabel*    bandLabel{nullptr};
        QLineEdit* lowFreq{nullptr};
        QLabel*    lowFreqLabel{nullptr};
        QLineEdit* highFreq{nullptr};
        QLabel*    highFreqLabel{nullptr};
        QComboBox* polarity{nullptr};
        QCheckBox* pttDependent{nullptr};
        QSpinBox*  pttDelay{nullptr};
        QSpinBox*  txDelay{nullptr};
    };
    BitWidgets bitWidgets;
    auto currentBit = std::make_shared<int>(0);
    QComboBox* bitTypeCombo;
    {
        bitPage = new QWidget;
        auto* vbox = new QVBoxLayout(bitPage);
        vbox->setSpacing(6);

        auto bitHeader = makeCableHeader(/*includeEnabled=*/true);
        bitNameEdit = bitHeader.nameEdit;
        bitEnabledCheck = bitHeader.enabledCheck;
        bitStatusLabel = bitHeader.statusLabel;
        bitTypeCombo = bitHeader.typeCombo;
        vbox->addWidget(bitHeader.group);

        auto* bitSplit = new QHBoxLayout;

        auto* bitListGroup = new QGroupBox("Bits");
        bitListGroup->setFixedWidth(90);
        auto* bitListVbox = new QVBoxLayout(bitListGroup);
        bitIndexList = new QListWidget;
        for (int b = 0; b < 8; ++b)
            bitIndexList->addItem(QString("Bit %1").arg(b));
        bitListVbox->addWidget(bitIndexList);
        bitSplit->addWidget(bitListGroup);

        auto* bitDetailGroup = new QGroupBox("Bit Settings");
        auto* bd = new QGridLayout(bitDetailGroup);
        bd->setSpacing(6);

        int row = 0;
        auto addRow = [&](const QString& label, QWidget* w) -> QLabel* {
            auto* lbl = new QLabel(label);
            bd->addWidget(lbl, row, 0);
            bd->addWidget(w, row, 1);
            ++row;
            return lbl;
        };

        bitWidgets.enabled = new QCheckBox;
        addRow("Enabled:", bitWidgets.enabled);

        bitWidgets.source = makeSourceCombo();
        addRow("Source:", bitWidgets.source);

        bitWidgets.sourceDetail = new QComboBox;
        bitWidgets.sourceDetail->setEditable(true);
        bitWidgets.sourceDetailLabel = addRow("Antenna/Slice:", bitWidgets.sourceDetail);

        bitWidgets.output = new QComboBox;
        bitWidgets.output->addItems({"band", "freq_range"});
        addRow("Output:", bitWidgets.output);

        bitWidgets.band = new QLineEdit;
        bitWidgets.band->setPlaceholderText("e.g. 20");
        bitWidgets.bandLabel = addRow("Band:", bitWidgets.band);

        bitWidgets.lowFreq = new QLineEdit;
        bitWidgets.lowFreq->setPlaceholderText("e.g. 0.100");
        bitWidgets.lowFreqLabel = addRow("Low Freq (MHz):", bitWidgets.lowFreq);

        bitWidgets.highFreq = new QLineEdit;
        bitWidgets.highFreq->setPlaceholderText("e.g. 54.000");
        bitWidgets.highFreqLabel = addRow("High Freq (MHz):", bitWidgets.highFreq);

        bitWidgets.polarity = new QComboBox;
        bitWidgets.polarity->addItems({"High", "Low"});
        addRow("Polarity:", bitWidgets.polarity);

        bitWidgets.pttDependent = new QCheckBox;
        addRow("PTT Dependent:", bitWidgets.pttDependent);

        bitWidgets.pttDelay = new QSpinBox;
        bitWidgets.pttDelay->setRange(0, 10000);
        bitWidgets.pttDelay->setSingleStep(5);
        bitWidgets.pttDelay->setSuffix(" ms");
        addRow("PTT Delay:", bitWidgets.pttDelay);

        bitWidgets.txDelay = new QSpinBox;
        bitWidgets.txDelay->setRange(0, 10000);
        bitWidgets.txDelay->setSingleStep(5);
        bitWidgets.txDelay->setSuffix(" ms");
        addRow("TX Delay:", bitWidgets.txDelay);

        bd->setRowStretch(row, 1);
        bitSplit->addWidget(bitDetailGroup, 1);

        vbox->addLayout(bitSplit);
        vbox->addStretch();
        stack->addWidget(bitPage);  // index 3
    }

    // Bit detail refresh helpers — output mode (band vs freq-range) and
    // source (antenna/slice sub-selector) each drive which sibling fields
    // are visible; kept as named lambdas so both the interactive wiring
    // below and the model-driven repopulation in showCableProps can call
    // the exact same logic.
    auto refreshBitOutputVisibility = [bitWidgets]() {
        const bool isFreqRange = (bitWidgets.output->currentText() == "freq_range");
        bitWidgets.band->setVisible(!isFreqRange);
        bitWidgets.bandLabel->setVisible(!isFreqRange);
        bitWidgets.lowFreq->setVisible(isFreqRange);
        bitWidgets.lowFreqLabel->setVisible(isFreqRange);
        bitWidgets.highFreq->setVisible(isFreqRange);
        bitWidgets.highFreqLabel->setVisible(isFreqRange);
    };
    auto refreshBitSourceDetail = [bitWidgets, sourceToProto, this]() {
        const QString proto = sourceToProto(bitWidgets.source->currentText());
        const bool needsDetail = (proto == "tx_ant" || proto == "rx_ant" || proto == "ordinal_slice");
        bitWidgets.sourceDetail->setVisible(needsDetail);
        bitWidgets.sourceDetailLabel->setVisible(needsDetail);
        if (!needsDetail) return;
        QSignalBlocker blocker(bitWidgets.sourceDetail);
        bitWidgets.sourceDetail->clear();
        if (proto == "ordinal_slice") {
            for (int i = 0; i < m_model->maxSlices(); ++i)
                bitWidgets.sourceDetail->addItem(QString::number(i));
        } else {
            bitWidgets.sourceDetail->addItems(m_model->knownAntennaTokens());
        }
    };
    refreshBitOutputVisibility();
    refreshBitSourceDetail();

    auto refreshBitDetail = [=]() {
        auto* item = cableList->currentItem();
        if (!item) return;
        const QString sn = item->data(Qt::UserRole).toString();
        if (!cableModel->cables().contains(sn)) return;
        const auto& cable = cableModel->cables()[sn];
        if (cable.type != "bit") return;
        const int b = qBound(0, *currentBit, 7);
        const auto& bit = cable.bits[b];

        QSignalBlocker blk1(bitWidgets.enabled), blk2(bitWidgets.source),
                       blk3(bitWidgets.sourceDetail), blk4(bitWidgets.output),
                       blk5(bitWidgets.band), blk6(bitWidgets.lowFreq),
                       blk7(bitWidgets.highFreq), blk8(bitWidgets.polarity),
                       blk9(bitWidgets.pttDependent), blk10(bitWidgets.pttDelay),
                       blk11(bitWidgets.txDelay);

        bitWidgets.enabled->setChecked(bit.enabled);
        bitWidgets.source->setCurrentIndex(protoToSource(bit.source));
        bitWidgets.output->setCurrentText(bit.output.isEmpty() ? "band" : bit.output);
        bitWidgets.band->setText(bit.band);
        bitWidgets.lowFreq->setText(QString::number(bit.lowFreqMhz, 'f', 3));
        bitWidgets.highFreq->setText(QString::number(bit.highFreqMhz, 'f', 3));
        bitWidgets.polarity->setCurrentIndex(bit.activeHigh ? 0 : 1);
        bitWidgets.pttDependent->setChecked(bit.pttDependent);
        bitWidgets.pttDelay->setValue(bit.pttDelayMs);
        bitWidgets.txDelay->setValue(bit.txDelayMs);

        refreshBitOutputVisibility();
        refreshBitSourceDetail();
        QString detailValue;
        if (bit.source == "tx_ant")           detailValue = bit.sourceTxAnt;
        else if (bit.source == "rx_ant")      detailValue = bit.sourceRxAnt;
        else if (bit.source == "ordinal_slice") detailValue = bit.sourceSlice;
        bitWidgets.sourceDetail->setCurrentText(detailValue);
    };

    // Page 4: Passthrough cable
    QWidget* ptPage;
    QLineEdit* ptNameEdit;
    QCheckBox* ptEnabledCheck;
    QLabel*    ptStatusLabel;
    SerialWidgets ptSerialWidgets;
    QComboBox* ptTypeCombo;
    {
        ptPage = new QWidget;
        auto* vbox = new QVBoxLayout(ptPage);
        vbox->setSpacing(6);

        auto ptHeader = makeCableHeader(/*includeEnabled=*/true);
        ptNameEdit = ptHeader.nameEdit;
        ptEnabledCheck = ptHeader.enabledCheck;
        ptStatusLabel = ptHeader.statusLabel;
        ptTypeCombo = ptHeader.typeCombo;
        vbox->addWidget(ptHeader.group);

        ptSerialWidgets = makeSerialGroup("Serial Parameters");
        vbox->addWidget(ptSerialWidgets.group);

        vbox->addStretch();
        stack->addWidget(ptPage);  // index 4
    }

    // Page 5: LDPA cable
    QWidget* ldpaPage;
    QLineEdit* ldpaNameEdit;
    QCheckBox* ldpaEnabledCheck;
    QLabel*    ldpaStatusLabel;
    QComboBox* ldpaTypeCombo;
    QComboBox* ldpaBandCombo;
    QCheckBox* ldpaPreampCheck;
    QComboBox* ldpaSourceCombo;
    {
        ldpaPage = new QWidget;
        auto* vbox = new QVBoxLayout(ldpaPage);
        vbox->setSpacing(6);

        auto ldpaHeader = makeCableHeader(/*includeEnabled=*/true);
        ldpaNameEdit = ldpaHeader.nameEdit;
        ldpaEnabledCheck = ldpaHeader.enabledCheck;
        ldpaStatusLabel = ldpaHeader.statusLabel;
        ldpaTypeCombo = ldpaHeader.typeCombo;
        vbox->addWidget(ldpaHeader.group);

        auto* ldpaGroup = new QGroupBox("LDPA Settings");
        auto* lg = new QGridLayout(ldpaGroup);
        lg->setSpacing(4);
        lg->addWidget(new QLabel("Band:"), 0, 0);
        // GuardedComboBox: scroll-wrapped tab + destructive `band=` on change.
        ldpaBandCombo = new GuardedComboBox;
        ldpaBandCombo->addItems({"2m", "4m"});
        ldpaBandCombo->setAccessibleName("LDPA band");
        ldpaBandCombo->setAccessibleDescription("LDPA amplifier band (2m or 4m)");
        lg->addWidget(ldpaBandCombo, 0, 1);
        ldpaPreampCheck = new QCheckBox("Preamp");
        lg->addWidget(ldpaPreampCheck, 1, 0, 1, 2);
        lg->addWidget(new QLabel("Source:"), 2, 0);
        ldpaSourceCombo = makeSourceCombo();
        lg->addWidget(ldpaSourceCombo, 2, 1);
        vbox->addWidget(ldpaGroup);

        vbox->addStretch();
        stack->addWidget(ldpaPage);  // index 5
    }

    // Page 6: Unconfigured cable (type is "invalid" or otherwise unrecognized —
    // a real, present cable that hasn't been assigned a type yet, distinct
    // from "nothing plugged in" at index 0)
    QWidget* unconfiguredPage;
    QLineEdit* unconfiguredNameEdit;
    QLabel*    unconfiguredStatusLabel;
    QComboBox* unconfiguredTypeCombo;
    QPushButton* unconfiguredRemoveBtn;
    {
        unconfiguredPage = new QWidget;
        auto* vbox = new QVBoxLayout(unconfiguredPage);
        vbox->setSpacing(6);

        auto unconfiguredHeader = makeCableHeader(/*includeEnabled=*/false);
        unconfiguredNameEdit = unconfiguredHeader.nameEdit;
        unconfiguredStatusLabel = unconfiguredHeader.statusLabel;
        unconfiguredTypeCombo = unconfiguredHeader.typeCombo;
        unconfiguredTypeCombo->setCurrentIndex(-1);  // force a real choice, no default
        vbox->addWidget(unconfiguredHeader.group);

        auto* note = new QLabel("Select a cable type to configure this device.");
        setTone(note, Tone::Hint);
        note->setWordWrap(true);
        vbox->addWidget(note);

        unconfiguredRemoveBtn = new QPushButton("Remove This Cable");
        unconfiguredRemoveBtn->setAutoDefault(false);
        vbox->addWidget(unconfiguredRemoveBtn);

        vbox->addStretch();
        stack->addWidget(unconfiguredPage);  // index 6
    }

    hbox->addWidget(stack, 1);

    // ── Populate cable list from model ──────────────────────────────────
    // A cable's color says whether it is enabled and plugged in.
    auto colorItem = [cableModel](QListWidgetItem* item) {
        const auto& cables = cableModel->cables();
        const auto it = cables.constFind(item->data(Qt::UserRole).toString());
        if (it == cables.constEnd()) {
            return;
        }
        const auto& theme = ThemeManager::instance();
        if (it->enabled && it->present)
            item->setForeground(theme.color(QStringLiteral("color.accent.success")));
        else if (it->enabled)
            item->setForeground(theme.color(QStringLiteral("color.accent.warning")));
        else
            item->setForeground(theme.color(QStringLiteral("color.canon.muted")));
    };
    auto refreshList = [cableList, cableModel, colorItem]() {
        QString prevSn;
        if (cableList->currentItem())
            prevSn = cableList->currentItem()->data(Qt::UserRole).toString();
        cableList->clear();
        for (auto it = cableModel->cables().begin(); it != cableModel->cables().end(); ++it) {
            const auto& cable = it.value();
            QString label = cable.name.isEmpty() ? cable.serialNumber : cable.name;
            label += QString(" [%1]").arg(cable.type.toUpper());
            if (!cable.present)
                label += " (unplugged)";
            auto* item = new QListWidgetItem(label);
            item->setData(Qt::UserRole, cable.serialNumber);
            colorItem(item);
            cableList->addItem(item);
            if (cable.serialNumber == prevSn)
                cableList->setCurrentItem(item);
        }
    };

    // ── Select cable → show properties ──────────────────────────────────
    auto showCableProps = [=](const QString& sn) {
        if (sn.isEmpty() || !cableModel->cables().contains(sn)) {
            stack->setCurrentIndex(0);
            return;
        }
        const auto& cable = cableModel->cables()[sn];
        const QString& t = cable.type;

        if (t == "cat") {
            stack->setCurrentIndex(1);
            QSignalBlocker b1(catNameEdit), b2(catEnabledCheck), b3(catSourceCombo),
                           b4(catAutoReportCheck), b5(catTypeCombo);
            QSignalBlocker b6(catSerialWidgets.speed), b7(catSerialWidgets.data),
                           b8(catSerialWidgets.parity), b9(catSerialWidgets.stop),
                           b10(catSerialWidgets.flow);
            catNameEdit->setText(cable.name);
            catEnabledCheck->setChecked(cable.enabled);
            catStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(catStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            catSourceCombo->setCurrentIndex(protoToSource(cable.source));
            catAutoReportCheck->setChecked(cable.autoReport);
            catTypeCombo->setCurrentIndex(protoToTypeIndex(t));

            catSerialWidgets.speed->setCurrentText(QString::number(cable.speed));
            catSerialWidgets.data->setCurrentText(QString::number(cable.dataBits));
            catSerialWidgets.parity->setCurrentText(cable.parity);
            catSerialWidgets.stop->setCurrentText(QString::number(cable.stopBits));
            catSerialWidgets.flow->setCurrentText(cable.flowControl);
        } else if (t == "bcd" || t == "vbcd" || t == "bcd_vbcd") {
            stack->setCurrentIndex(2);
            QSignalBlocker b1(bcdNameEdit), b2(bcdEnabledCheck), b3(bcdSourceCombo),
                           b4(bcdTypeCombo), b5(bcdPolarityCombo), b6(bcdCableTypeCombo);
            bcdNameEdit->setText(cable.name);
            bcdEnabledCheck->setChecked(cable.enabled);
            bcdStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(bcdStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            bcdSourceCombo->setCurrentIndex(protoToSource(cable.source));
            if (t == "vbcd") bcdTypeCombo->setCurrentIndex(1);
            else if (t == "bcd_vbcd") bcdTypeCombo->setCurrentIndex(2);
            else bcdTypeCombo->setCurrentIndex(0);
            bcdPolarityCombo->setCurrentIndex(cable.activeHigh ? 0 : 1);
            bcdCableTypeCombo->setCurrentIndex(protoToTypeIndex(t));
        } else if (t == "bit") {
            stack->setCurrentIndex(3);
            QSignalBlocker b1(bitNameEdit), b2(bitEnabledCheck), b3(bitTypeCombo);
            bitNameEdit->setText(cable.name);
            bitEnabledCheck->setChecked(cable.enabled);
            bitStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(bitStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            bitTypeCombo->setCurrentIndex(protoToTypeIndex(t));
            if (bitIndexList->currentRow() < 0) {
                QSignalBlocker blk(bitIndexList);
                bitIndexList->setCurrentRow(0);
            }
            refreshBitDetail();
        } else if (t == "passthrough") {
            stack->setCurrentIndex(4);
            QSignalBlocker b1(ptNameEdit), b2(ptEnabledCheck), b3(ptTypeCombo);
            QSignalBlocker b4(ptSerialWidgets.speed), b5(ptSerialWidgets.data),
                           b6(ptSerialWidgets.parity), b7(ptSerialWidgets.stop),
                           b8(ptSerialWidgets.flow);
            ptNameEdit->setText(cable.name);
            ptEnabledCheck->setChecked(cable.enabled);
            ptStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(ptStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            ptTypeCombo->setCurrentIndex(protoToTypeIndex(t));

            ptSerialWidgets.speed->setCurrentText(QString::number(cable.speed));
            ptSerialWidgets.data->setCurrentText(QString::number(cable.dataBits));
            ptSerialWidgets.parity->setCurrentText(cable.parity);
            ptSerialWidgets.stop->setCurrentText(QString::number(cable.stopBits));
            ptSerialWidgets.flow->setCurrentText(cable.flowControl);
        } else if (t == "ldpa") {
            stack->setCurrentIndex(5);
            QSignalBlocker b1(ldpaNameEdit), b2(ldpaEnabledCheck), b3(ldpaTypeCombo),
                           b4(ldpaBandCombo), b5(ldpaPreampCheck), b6(ldpaSourceCombo);
            ldpaNameEdit->setText(cable.name);
            ldpaEnabledCheck->setChecked(cable.enabled);
            ldpaStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(ldpaStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            ldpaTypeCombo->setCurrentIndex(protoToTypeIndex(t));
            ldpaBandCombo->setCurrentIndex(cable.ldpaBand == "4" ? 1 : 0);
            ldpaPreampCheck->setChecked(cable.preamp);
            ldpaSourceCombo->setCurrentIndex(protoToSource(cable.source));
        } else {
            // "invalid" or any other unrecognized type: a real, present cable
            // that hasn't been assigned a type yet — distinct from "nothing
            // plugged in" (index 0), which is handled by the isEmpty()/
            // not-found guard above and by the cableRemoved handler.
            stack->setCurrentIndex(6);
            QSignalBlocker b1(unconfiguredNameEdit), b2(unconfiguredTypeCombo);
            unconfiguredNameEdit->setText(cable.name);
            unconfiguredStatusLabel->setText(cable.present ? "Plugged In" : "Unplugged");
            setTone(unconfiguredStatusLabel, cable.present ? Tone::Ok : Tone::Hint);
            unconfiguredTypeCombo->setCurrentIndex(-1);
        }
    };

    connect(cableList, &QListWidget::currentItemChanged, this,
            [showCableProps](QListWidgetItem* current, QListWidgetItem*) {
        if (current)
            showCableProps(current->data(Qt::UserRole).toString());
    });

    // ── Wire model signals ──────────────────────────────────────────────
    connect(cableModel, &UsbCableModel::cableAdded, this,
            [refreshList, cableList, showCableProps, pendingTypeChangeSn](const QString& sn) {
        refreshList();
        // A retype tears the old cable entry down and rebuilds it fresh
        // (UsbCableModel::applyStatus), which drops the list selection along
        // the way (see the cableRemoved handler below). Reselect and
        // repopulate the detail panel so a successful retype doesn't leave
        // it stuck on the empty-state page until manually re-clicked.
        if (*pendingTypeChangeSn == sn) {
            pendingTypeChangeSn->clear();
            for (int i = 0; i < cableList->count(); ++i) {
                if (cableList->item(i)->data(Qt::UserRole).toString() == sn) {
                    cableList->setCurrentItem(cableList->item(i));
                    break;
                }
            }
            showCableProps(sn);
        }
    });
    connect(cableModel, &UsbCableModel::cableRemoved, this,
            [refreshList, stack, pendingTypeChangeSn](const QString& sn) {
        refreshList();
        stack->setCurrentIndex(0);
        // Defer the clear to the next event-loop tick: a genuine retype's own
        // cableAdded for this serial fires synchronously right after this
        // handler returns (same applyStatus() call) and clears the pointer
        // itself first, so this is a no-op for that case. It only matters for
        // a standalone removal unrelated to any pending retype, preventing a
        // later unplug/replug's cableAdded from being mistaken for a retype
        // completion.
        if (*pendingTypeChangeSn == sn) {
            QTimer::singleShot(0, [pendingTypeChangeSn, sn]() {
                if (*pendingTypeChangeSn == sn) {
                    pendingTypeChangeSn->clear();
                }
            });
        }
    });
    connect(cableModel, &UsbCableModel::cableChanged, this,
            [refreshList, cableList, showCableProps](const QString& sn) {
        refreshList();
        if (cableList->currentItem() &&
            cableList->currentItem()->data(Qt::UserRole).toString() == sn)
            showCableProps(sn);
    });

    // ── Wire property edits → commands ──────────────────────────────────
    // CAT
    auto sendCatProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(catNameEdit, &QLineEdit::editingFinished, this, [catNameEdit, sendCatProp]() {
        sendCatProp(UsbField::Name, catNameEdit->text());
    });
    connect(catEnabledCheck, &QCheckBox::toggled, this, [sendCatProp](bool on) {
        sendCatProp(UsbField::Enabled, on ? "1" : "0");
    });
    connect(catSourceCombo, &QComboBox::currentTextChanged, this,
            [sendCatProp, sourceToProto](const QString& text) {
        sendCatProp(UsbField::Source, sourceToProto(text));
    });
    connect(catAutoReportCheck, &QCheckBox::toggled, this, [sendCatProp](bool on) {
        sendCatProp(UsbField::AutoReport, on ? "1" : "0");
    });
    wireTypeCombo(catTypeCombo);

    connect(catSerialWidgets.speed, &QComboBox::currentTextChanged, this, [sendCatProp](const QString& val) { sendCatProp(UsbField::SerialSpeed, val); });
    connect(catSerialWidgets.data, &QComboBox::currentTextChanged, this, [sendCatProp](const QString& val) { sendCatProp(UsbField::DataBits, val); });
    connect(catSerialWidgets.parity, &QComboBox::currentTextChanged, this, [sendCatProp](const QString& val) { sendCatProp(UsbField::Parity, val); });
    connect(catSerialWidgets.stop, &QComboBox::currentTextChanged, this, [sendCatProp](const QString& val) { sendCatProp(UsbField::StopBits, val); });
    connect(catSerialWidgets.flow, &QComboBox::currentTextChanged, this, [sendCatProp](const QString& val) { sendCatProp(UsbField::FlowControl, val); });

    // BCD
    auto sendBcdProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(bcdNameEdit, &QLineEdit::editingFinished, this, [bcdNameEdit, sendBcdProp]() {
        sendBcdProp(UsbField::Name, bcdNameEdit->text());
    });
    connect(bcdEnabledCheck, &QCheckBox::toggled, this, [sendBcdProp](bool on) {
        sendBcdProp(UsbField::Enabled, on ? "1" : "0");
    });
    connect(bcdTypeCombo, &QComboBox::currentIndexChanged, this,
            [sendBcdProp](int idx) {
        static const char* types[] = {"bcd", "vbcd", "bcd_vbcd"};
        if (idx >= 0 && idx < 3) sendBcdProp(UsbField::Type, types[idx]);
    });
    connect(bcdPolarityCombo, &QComboBox::currentIndexChanged, this,
            [sendBcdProp](int idx) {
        sendBcdProp(UsbField::ActiveHigh, idx == 0 ? "active_high" : "active_low");
    });
    connect(bcdSourceCombo, &QComboBox::currentTextChanged, this,
            [sendBcdProp, sourceToProto](const QString& text) {
        sendBcdProp(UsbField::Source, sourceToProto(text));
    });
    wireTypeCombo(bcdCableTypeCombo);

    // Whole-cable identity and enable settings stay distinct from bit settings.
    auto sendBitProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(bitNameEdit, &QLineEdit::editingFinished, this, [bitNameEdit, sendBitProp]() {
        sendBitProp(UsbField::Name, bitNameEdit->text());
    });
    connect(bitEnabledCheck, &QCheckBox::toggled, this, [sendBitProp](bool on) {
        sendBitProp(UsbField::Enabled, on ? "1" : "0");
    });
    wireTypeCombo(bitTypeCombo);

    // Detail controls edit the currently selected bit, not the cable header.
    auto sendBitFieldProp = [cableModel, cableList, currentBit](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val, *currentBit);
    };
    connect(bitWidgets.enabled, &QCheckBox::toggled, this, [sendBitFieldProp](bool on) {
        sendBitFieldProp(UsbField::Enabled, on ? "1" : "0");
    });
    connect(bitWidgets.source, &QComboBox::currentTextChanged, this,
            [sendBitFieldProp, sourceToProto, refreshBitSourceDetail](const QString& text) {
        sendBitFieldProp(UsbField::Source, sourceToProto(text));
        refreshBitSourceDetail();
    });
    connect(bitWidgets.sourceDetail, &QComboBox::currentTextChanged, this,
            [sendBitFieldProp, sourceToProto, bitWidgets](const QString& text) {
        if (text.isEmpty()) return;
        const QString proto = sourceToProto(bitWidgets.source->currentText());
        if (proto == "tx_ant") sendBitFieldProp(UsbField::SourceTxAntenna, text);
        else if (proto == "rx_ant") sendBitFieldProp(UsbField::SourceRxAntenna, text);
        else if (proto == "ordinal_slice") sendBitFieldProp(UsbField::SourceSlice, text);
    });
    connect(bitWidgets.output, &QComboBox::currentTextChanged, this,
            [sendBitFieldProp, refreshBitOutputVisibility](const QString& text) {
        sendBitFieldProp(UsbField::Output, text);
        refreshBitOutputVisibility();
    });
    connect(bitWidgets.band, &QLineEdit::editingFinished, this, [sendBitFieldProp, bitWidgets]() {
        sendBitFieldProp(UsbField::Band, bitWidgets.band->text());
    });
    connect(bitWidgets.lowFreq, &QLineEdit::editingFinished, this, [sendBitFieldProp, bitWidgets]() {
        sendBitFieldProp(UsbField::LowFrequencyMhz, bitWidgets.lowFreq->text());
    });
    connect(bitWidgets.highFreq, &QLineEdit::editingFinished, this, [sendBitFieldProp, bitWidgets]() {
        sendBitFieldProp(UsbField::HighFrequencyMhz, bitWidgets.highFreq->text());
    });
    connect(bitWidgets.polarity, &QComboBox::currentTextChanged, this,
            [sendBitFieldProp](const QString& text) {
        sendBitFieldProp(UsbField::ActiveHigh, text == "High" ? "active_high" : "active_low");
    });
    connect(bitWidgets.pttDependent, &QCheckBox::toggled, this, [sendBitFieldProp](bool on) {
        sendBitFieldProp(UsbField::PttDependent, on ? "1" : "0");
    });
    connect(bitWidgets.pttDelay, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [sendBitFieldProp](int val) {
        sendBitFieldProp(UsbField::PttDelayMs, QString::number(val));
    });
    connect(bitWidgets.txDelay, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [sendBitFieldProp](int val) {
        sendBitFieldProp(UsbField::TxDelayMs, QString::number(val));
    });
    connect(bitIndexList, &QListWidget::currentRowChanged, this,
            [currentBit, refreshBitDetail](int row) {
        if (row < 0) return;
        *currentBit = row;
        refreshBitDetail();
    });

    // Passthrough
    auto sendPtProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(ptNameEdit, &QLineEdit::editingFinished, this, [ptNameEdit, sendPtProp]() {
        sendPtProp(UsbField::Name, ptNameEdit->text());
    });
    connect(ptEnabledCheck, &QCheckBox::toggled, this, [sendPtProp](bool on) {
        sendPtProp(UsbField::Enabled, on ? "1" : "0");
    });
    wireTypeCombo(ptTypeCombo);

    // LDPA
    auto sendLdpaProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(ldpaNameEdit, &QLineEdit::editingFinished, this, [ldpaNameEdit, sendLdpaProp]() {
        sendLdpaProp(UsbField::Name, ldpaNameEdit->text());
    });
    connect(ldpaEnabledCheck, &QCheckBox::toggled, this, [sendLdpaProp](bool on) {
        sendLdpaProp(UsbField::Enabled, on ? "1" : "0");
    });
    wireTypeCombo(ldpaTypeCombo);
    connect(ldpaBandCombo, &QComboBox::currentIndexChanged, this,
            [sendLdpaProp](int idx) {
        sendLdpaProp(UsbField::Band, idx == 1 ? "4" : "2");
    });
    connect(ldpaPreampCheck, &QCheckBox::toggled, this, [sendLdpaProp](bool on) {
        sendLdpaProp(UsbField::Preamp, on ? "1" : "0");
    });
    connect(ldpaSourceCombo, &QComboBox::currentTextChanged, this,
            [sendLdpaProp, sourceToProto](const QString& text) {
        sendLdpaProp(UsbField::Source, sourceToProto(text));
    });

    // Unconfigured cable
    auto sendUnconfiguredProp = [cableModel, cableList](UsbField field, const QString& val) {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestSetting(item->data(Qt::UserRole).toString(), field, val);
    };
    connect(unconfiguredNameEdit, &QLineEdit::editingFinished, this,
            [unconfiguredNameEdit, sendUnconfiguredProp]() {
        sendUnconfiguredProp(UsbField::Name, unconfiguredNameEdit->text());
    });
    wireTypeCombo(unconfiguredTypeCombo);
    connect(unconfiguredRemoveBtn, &QPushButton::clicked, this, [cableModel, cableList]() {
        auto* item = cableList->currentItem();
        if (!item) return;
        cableModel->requestRemoval(item->data(Qt::UserRole).toString());
    });

    connect(ptSerialWidgets.speed, &QComboBox::currentTextChanged, this, [sendPtProp](const QString& val) { sendPtProp(UsbField::SerialSpeed, val); });
    connect(ptSerialWidgets.data, &QComboBox::currentTextChanged, this, [sendPtProp](const QString& val) { sendPtProp(UsbField::DataBits, val); });
    connect(ptSerialWidgets.parity, &QComboBox::currentTextChanged, this, [sendPtProp](const QString& val) { sendPtProp(UsbField::Parity, val); });
    connect(ptSerialWidgets.stop, &QComboBox::currentTextChanged, this, [sendPtProp](const QString& val) { sendPtProp(UsbField::StopBits, val); });
    connect(ptSerialWidgets.flow, &QComboBox::currentTextChanged, this, [sendPtProp](const QString& val) { sendPtProp(UsbField::FlowControl, val); });

    // Initial populate
    refreshList();
    // The item colors are resolved tokens: re-resolve them on a theme switch,
    // leaving the list and the cable being edited as they are.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, cableList,
            [cableList, colorItem]() {
        for (int i = 0; i < cableList->count(); ++i)
            colorItem(cableList->item(i));
    });

    return page;
}

#ifdef HAVE_SERIALPORT
QWidget* RadioSetupDialog::buildSerialTab()
{
    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(8);
    vbox->setContentsMargins(8, 8, 8, 8);

    auto& settings = AppSettings::instance();

    // ── USB control surfaces (Ulanzi Dial, StreamDeck+) (#3257) ──────────
    // The Ulanzi Dial is on by default: every backend detects the dial before
    // claiming it, so only a present dial reaches the macOS Input Monitoring
    // prompt. HID encoders stay opt-in because the first call into the HID
    // encoder backend triggers that prompt (kIOHIDOptionsTypeSeizeDevice
    // in the IOKit-direct backend, hid_open() in HIDAPI). Defaulting them off
    // means the prompt only ever fires for users who actually own and want to
    // use the hardware.
    {
        auto* group = new QGroupBox("USB Control Surfaces");
        auto* gvbox = new QVBoxLayout(group);
        gvbox->setSpacing(6);

        auto* note = new QLabel(
            "A connected Ulanzi Dial is detected and used automatically; turn "
            "it off to leave the dial's media keys to the operating system. "
            "Enable HID encoders only if you connect one. On macOS, AetherSDR "
            "asks for Input Monitoring permission the first time it claims "
            "one of these devices.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        gvbox->addWidget(note);

        auto* ulanziEnable = new QCheckBox("Use a Ulanzi Dial when detected");
        ulanziEnable->setChecked(UlanziDialMappings::enabled());
        connect(ulanziEnable, &QCheckBox::toggled, this, [this](bool on) {
            UlanziDialMappings::setEnabled(on);
            emit serialSettingsChanged();
        });
        gvbox->addWidget(ulanziEnable);

#ifdef HAVE_HIDAPI
        auto* hidEnable = new QCheckBox(
            "Enable HID encoders / StreamDeck+ (RC-28, PowerMate, ShuttleXpress, …)");
        hidEnable->setChecked(
            settings.value("HidEncoderEnabled", "False").toString() == "True");
        connect(hidEnable, &QCheckBox::toggled, this, [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("HidEncoderEnabled", on ? "True" : "False");
            s.save();
            emit serialSettingsChanged();
        });
        gvbox->addWidget(hidEnable);
#endif

        vbox->addWidget(group);
    }

    // ── Port Configuration ───────────────────────────────────────────────
    {
        auto* group = new QGroupBox("Port Configuration");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(4);

        // Port selector + manual entry for non-standard TTYs (#897)
        grid->addWidget(new QLabel("Port:"), 0, 0);
        auto* portCombo = new QComboBox;
        portCombo->setMinimumWidth(200);
        QString savedPort = settings.value("SerialPortName", "").toString();
        auto* customEdit = new QLineEdit;
        customEdit->setPlaceholderText("/dev/ttyr0");
        bool isCustom = populateSerialPortCombo(portCombo, customEdit, savedPort);
        // Refresh sits beside the port it rescans. The row keeps its own
        // width (rsPacked: no trailing stretch), so the grid still spreads
        // its caption: value pairs.
        auto* portRow = new QHBoxLayout;
        portRow->setProperty("rsPacked", true);
        portRow->addWidget(portCombo);
        grid->addLayout(portRow, 0, 1, 1, 3);

        auto* refreshBtn = new QPushButton("Refresh");
        // Let native style (notably macOS) drive the button height; a fixed
        // 24 px clipped the macOS button bezel and label baseline.
        refreshBtn->setMinimumHeight(24);
        portRow->addWidget(refreshBtn);

        // Custom port row — hidden unless "Custom..." selected or saved port is custom
        auto* customLabel = new QLabel("Path:");
        grid->addWidget(customLabel, 1, 0);
        grid->addWidget(customEdit, 1, 1, 1, 3);
        // Show only after parenting: a visible parentless widget is a transient window.
        customLabel->setVisible(isCustom);
        customEdit->setVisible(isCustom);

        connect(portCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [portCombo, customLabel, customEdit](int idx) {
            bool custom = (portCombo->itemData(idx).toString() == "__custom__");
            customLabel->setVisible(custom);
            customEdit->setVisible(custom);
        });

        // Re-enumerate through the shared helper, which reselects by port NAME.
        // The hand-rolled version this replaces removed every row but
        // "Custom..." and then re-inserted ahead of it — leaving the selection
        // parked on "Custom..." whatever it had been, so pressing Refresh with
        // a real port chosen silently swapped the operator onto the manual-path
        // entry and revealed the Path row.
        auto reseedPorts = [combo = QPointer<QComboBox>(portCombo),
                            label = QPointer<QLabel>(customLabel),
                            edit = QPointer<QLineEdit>(customEdit)]() {
            if (!combo || !edit)
                return;
            const bool custom = refreshSerialPortCombo(combo, edit);
            if (label) label->setVisible(custom);
            edit->setVisible(custom);
        };
        connect(refreshBtn, &QPushButton::clicked, this, reseedPorts);
        m_serialPortReseeds.append(reseedPorts);

        // Baud rate
        grid->addWidget(new QLabel("Baud:"), 2, 0);
        auto* baudCombo = new QComboBox;
        for (int b : {9600, 19200, 38400, 57600, 115200})
            baudCombo->addItem(QString::number(b), b);
        int savedBaud = settings.value("SerialBaudRate", "9600").toInt();
        baudCombo->setCurrentIndex(baudCombo->findData(savedBaud));
        grid->addWidget(baudCombo, 2, 1);

        // Data bits
        grid->addWidget(new QLabel("Data:"), 2, 2);
        auto* dataCombo = new QComboBox;
        dataCombo->addItem("8", 8);
        dataCombo->addItem("7", 7);
        int savedData = settings.value("SerialDataBits", "8").toInt();
        dataCombo->setCurrentIndex(dataCombo->findData(savedData));
        grid->addWidget(dataCombo, 2, 3);

        // Parity
        grid->addWidget(new QLabel("Parity:"), 3, 0);
        auto* parityCombo = new QComboBox;
        parityCombo->addItem("None", 0);
        parityCombo->addItem("Even", 2);
        parityCombo->addItem("Odd", 3);
        int savedParity = settings.value("SerialParity", "0").toInt();
        parityCombo->setCurrentIndex(parityCombo->findData(savedParity));
        grid->addWidget(parityCombo, 3, 1);

        // Stop bits
        grid->addWidget(new QLabel("Stop:"), 3, 2);
        auto* stopCombo = new QComboBox;
        stopCombo->addItem("1", 1);
        stopCombo->addItem("2", 2);
        int savedStop = settings.value("SerialStopBits", "1").toInt();
        stopCombo->setCurrentIndex(stopCombo->findData(savedStop));
        grid->addWidget(stopCombo, 3, 3);

        vbox->addWidget(group);

        // Save port settings on any change
        auto savePort = [portCombo, customEdit, baudCombo, dataCombo, parityCombo, stopCombo]() {
            auto& s = AppSettings::instance();
            QString port = portCombo->currentData().toString();
            if (port == "__custom__") {
                port = customEdit->text().trimmed();
            }
            s.setValue("SerialPortName", port);
            s.setValue("SerialBaudRate", baudCombo->currentData().toString());
            s.setValue("SerialDataBits", dataCombo->currentData().toString());
            s.setValue("SerialParity", parityCombo->currentData().toString());
            s.setValue("SerialStopBits", stopCombo->currentData().toString());
            s.save();
        };
        connect(portCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, savePort);
        connect(customEdit, &QLineEdit::textChanged, this, savePort);
        connect(baudCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, savePort);
        connect(dataCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, savePort);
        connect(parityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, savePort);
        connect(stopCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, savePort);
    }

    // ── Pin Assignment ───────────────────────────────────────────────────
    {
        auto* group = new QGroupBox("Pin Assignment");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(4);

        auto* headerPin = new QLabel("Pin");
        auto* headerFn  = new QLabel("Function");
        auto* headerPol = new QLabel("Polarity");
        // Column headings in the heading tone, as on the Antennas page.
        setTone(headerPin, Tone::Heading);
        setTone(headerFn, Tone::Heading);
        setTone(headerPol, Tone::Heading);
        grid->addWidget(headerPin, 0, 0);
        grid->addWidget(headerFn,  0, 1);
        grid->addWidget(headerPol, 0, 2);

        auto makeFnCombo = [this](const QString& savedKey) {
            auto* combo = new QComboBox;
            combo->addItem("None",   "None");
            combo->addItem("PTT",    "PTT");
            combo->addItem("CW Key", "CwKey");
            combo->addItem("CW PTT", "CwPTT");
            QString saved = AppSettings::instance().value(savedKey, "None").toString();
            for (int i = 0; i < combo->count(); ++i)
                if (combo->itemData(i).toString() == saved) { combo->setCurrentIndex(i); break; }
            connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [savedKey, combo]() {
                auto& s = AppSettings::instance();
                s.setValue(savedKey, combo->currentData().toString());
                s.save();
            });
            return combo;
        };

        auto makePolCombo = [this](const QString& savedKey) {
            auto* combo = new QComboBox;
            combo->addItem("Active High", "ActiveHigh");
            combo->addItem("Active Low",  "ActiveLow");
            QString saved = AppSettings::instance().value(savedKey, "ActiveHigh").toString();
            combo->setCurrentIndex(saved == "ActiveLow" ? 1 : 0);
            connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [savedKey, combo]() {
                auto& s = AppSettings::instance();
                s.setValue(savedKey, combo->currentData().toString());
                s.save();
            });
            return combo;
        };

        // DTR row
        grid->addWidget(new QLabel("DTR"), 1, 0);
        grid->addWidget(makeFnCombo("SerialDtrFunction"), 1, 1);
        grid->addWidget(makePolCombo("SerialDtrPolarity"), 1, 2);

        // RTS row
        grid->addWidget(new QLabel("RTS"), 2, 0);
        grid->addWidget(makeFnCombo("SerialRtsFunction"), 2, 1);
        grid->addWidget(makePolCombo("SerialRtsPolarity"), 2, 2);

        // Input pin function combo (different options than output)
        auto makeInputFnCombo = [this](const QString& savedKey) {
            auto* combo = new QComboBox;
            combo->addItem("None",         "None");
            combo->addItem("PTT Input",    "PttInput");
            combo->addItem("CW Key Input", "CwKeyInput");
            combo->addItem("CW Dit Input", "CwDitInput");
            combo->addItem("CW Dah Input", "CwDahInput");
            QString saved = AppSettings::instance().value(savedKey, "None").toString();
            for (int i = 0; i < combo->count(); ++i)
                if (combo->itemData(i).toString() == saved) { combo->setCurrentIndex(i); break; }
            connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [savedKey, combo]() {
                auto& s = AppSettings::instance();
                s.setValue(savedKey, combo->currentData().toString());
                s.save();
            });
            return combo;
        };

        // CTS row (input)
        auto* ctsLabel = new QLabel("CTS");
        applyLabelStyle(ctsLabel);
        grid->addWidget(ctsLabel, 3, 0);
        grid->addWidget(makeInputFnCombo("SerialCtsFunction"), 3, 1);
        grid->addWidget(makePolCombo("SerialCtsPolarity"), 3, 2);

        // DSR row (input)
        auto* dsrLabel = new QLabel("DSR");
        applyLabelStyle(dsrLabel);
        grid->addWidget(dsrLabel, 4, 0);
        grid->addWidget(makeInputFnCombo("SerialDsrFunction"), 4, 1);
        grid->addWidget(makePolCombo("SerialDsrPolarity"), 4, 2);

        // DCD row (input) — added for accessories that wire to the FTDI
        // chip's DCD# pin (e.g. HaliKey Serial from Halibut Electronics,
        // whose TRS Ring is wired to both DSR and DCD).
        auto* dcdLabel = new QLabel("DCD");
        applyLabelStyle(dcdLabel);
        grid->addWidget(dcdLabel, 5, 0);
        grid->addWidget(makeInputFnCombo("SerialDcdFunction"), 5, 1);
        grid->addWidget(makePolCombo("SerialDcdPolarity"), 5, 2);

        // Paddle swap
        auto* swapCb = new QCheckBox("Paddle Swap (swap dit/dah)");
        swapCb->setChecked(AppSettings::instance().value("SerialPaddleSwap", "False").toString() == "True");
        connect(swapCb, &QCheckBox::toggled, this, [](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("SerialPaddleSwap", on ? "True" : "False");
            s.save();
        });
        grid->addWidget(swapCb, 6, 0, 1, 3);

        vbox->addWidget(group);
    }

    // ── Open / Close / Auto-open ────────────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(8);


        auto* openBtn = new QPushButton("Open");
        // Min-width rather than fixed-width: macOS native button metrics need
        // more horizontal room than the 80 px Windows/Fusion baseline.
        openBtn->setMinimumWidth(80);
        setButtonRole(openBtn, ButtonRole::Select);
        auto* closeBtn = new QPushButton("Close");
        closeBtn->setMinimumWidth(80);
        setButtonRole(closeBtn, ButtonRole::Select);

        auto* statusLabel = new QLabel;

        row->addWidget(openBtn);
        row->addWidget(closeBtn);
        row->addWidget(statusLabel);
        row->addStretch();

        auto updatePortStatus = [openBtn, closeBtn, statusLabel]() {
            bool open = AppSettings::instance().value("SerialPortOpen", "False").toString() == "True";
            openBtn->setEnabled(!open);
            closeBtn->setEnabled(open);
            if (open) {
                statusLabel->setText("Open");
                setTone(statusLabel, Tone::Ok);
            } else {
                statusLabel->setText("Closed");
                setTone(statusLabel, Tone::Hint);
            }
        };

        connect(openBtn, &QPushButton::clicked, this, [this, updatePortStatus]() {
            auto& s = AppSettings::instance();
            s.setValue("SerialPortOpen", "True");
            s.save();
            updatePortStatus();
            emit serialSettingsChanged();
        });

        connect(closeBtn, &QPushButton::clicked, this, [this, updatePortStatus]() {
            auto& s = AppSettings::instance();
            s.setValue("SerialPortOpen", "False");
            s.save();
            updatePortStatus();
            emit serialSettingsChanged();
        });

        updatePortStatus();
        // In a group like everything else on the page, not loose between
        // Pin Assignment and the FlexControl knob.
        auto* connectionGroup = new QGroupBox("Connection");
        auto* connectionBox = new QVBoxLayout(connectionGroup);
        connectionBox->setSpacing(6);
        connectionBox->addLayout(row);
        vbox->addWidget(connectionGroup);

        auto* autoOpen = new QCheckBox("Auto-open serial port on startup");
        autoOpen->setChecked(settings.value("SerialAutoOpen", "False").toString() == "True");
        connect(autoOpen, &QCheckBox::toggled, this, [](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("SerialAutoOpen", on ? "True" : "False");
            s.save();
        });
        connectionBox->addWidget(autoOpen);
    }

    // ── FlexControl tuning knob ────────────────────────────────────────
    {
        auto* group = new QGroupBox("FlexControl Tuning Knob");
        m_flexControlGroup = group;
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        // Status
        auto* fcStatusLabel = new QLabel("Not detected");
        setTone(fcStatusLabel, Tone::Hint);
        m_flexControlStatusLabel = fcStatusLabel;
        grid->addWidget(new QLabel("Status:"), 0, 0);
        grid->addWidget(fcStatusLabel, 0, 1);

        // Detect / Close buttons
        auto* fcDetectBtn = new QPushButton("Detect");
        // Same macOS-native-metrics consideration as the Open/Close pair above.
        fcDetectBtn->setMinimumWidth(80);
        auto* fcCloseBtn = new QPushButton("Close");
        fcCloseBtn->setMinimumWidth(80);
        fcCloseBtn->setEnabled(false);
        m_flexControlDetectButton = fcDetectBtn;
        m_flexControlCloseButton = fcCloseBtn;

        auto* btnRow = new QHBoxLayout;
        btnRow->addWidget(fcDetectBtn);
        btnRow->addWidget(fcCloseBtn);
        btnRow->addStretch();
        grid->addLayout(btnRow, 0, 2);

        // Update status display
        connect(fcDetectBtn, &QPushButton::clicked, this, [this] {
            QString port = FlexControlManager::detectPort();
            if (port.isEmpty()) {
                setFlexControlConnectionStatus(false);
                return;
            }
            // Store port for MainWindow to open
            auto& s = AppSettings::instance();
            s.setValue("FlexControlPort", port);
            s.setValue("FlexControlOpen", "True");
            s.save();
            emit serialSettingsChanged();
        });
        connect(fcCloseBtn, &QPushButton::clicked, this, [this] {
            auto& s = AppSettings::instance();
            s.setValue("FlexControlOpen", "False");
            s.save();
            setFlexControlConnectionStatus(false);
            emit serialSettingsChanged();
        });

        // Show current state from settings
        if (settings.value("FlexControlOpen", "False").toString() == "True") {
            QString port = settings.value("FlexControlPort").toString();
            if (!port.isEmpty())
                setFlexControlConnectionStatus(true, port);
        }

        // Button action configuration
        static const QStringList actions = {
            "None", "StepUp", "StepDown", "ToggleMox",
            "ToggleTune", "ToggleMute", "ToggleLock",
            "BandZoom", "SegmentZoom",
            "NextSlice", "PrevSlice",
            "SplitActiveSlice",
            "SplitMonitorTx",
            "ToggleAgc", "VolumeUp", "VolumeDown",
            "WheelFrequency", "WheelVolume", "WheelPower",
            "WheelRit", "WheelXit",
            "WheelSliceAudio",
            "WheelHeadphoneVolume",
            "WheelAgcT", "WheelApf", "WheelCwSpeed",
            "ClearRit", "ClearXit", "ToggleApf",
            "CwxF1", "CwxF2", "CwxF3", "CwxF4",
            "CwxF5", "CwxF6", "CwxF7", "CwxF8",
            "CwxF9", "CwxF10", "CwxF11", "CwxF12"
        };
        static const char* defaultActions[4][2] = {
            {"StepUp", "StepDown"},
            {"ToggleMox", "ToggleTune"},
            {"ToggleMute", "ToggleLock"},
            {"StepUp", "StepDown"},      // Knob button
        };
        static const char* btnLabels[4] = {"Button 1:", "Button 2:", "Button 3:", "Knob Button:"};
        static const char* actLabels[2] = {"Tap", "Double"};

        for (int b = 0; b < 4; ++b) {
            grid->addWidget(new QLabel(btnLabels[b]), b + 1, 0);
            auto* row = new QHBoxLayout;
            for (int a = 0; a < 2; ++a) {
                row->addWidget(new QLabel(actLabels[a]));
                auto* combo = new QComboBox;
                combo->addItems(actions);
                QString key = QString("FlexControlBtn%1Action%2").arg(b + 1).arg(a);
                QString current = settings.value(key, defaultActions[b][a]).toString();
                int idx = actions.indexOf(current);
                if (idx >= 0) combo->setCurrentIndex(idx);
                m_flexControlActionCombos.insert(key, combo);
                m_flexControlActionDefaults.insert(key, QString::fromLatin1(defaultActions[b][a]));
                connect(combo, &QComboBox::currentTextChanged, this, [this, key](const QString& text) {
                    auto& s = AppSettings::instance();
                    s.setValue(key, text);
                    s.save();
                    emit serialSettingsChanged();
                });
                row->addWidget(combo);
            }
            row->addStretch();
            grid->addLayout(row, b + 1, 1, 1, 2);
        }

        // Auto-detect checkbox
        auto* autoDetect = new QCheckBox("Auto-detect on startup");
        autoDetect->setChecked(settings.value("FlexControlAutoDetect", "True").toString() == "True");
        connect(autoDetect, &QCheckBox::toggled, this, [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("FlexControlAutoDetect", on ? "True" : "False");
            s.save();
            emit serialSettingsChanged();
        });
        grid->addWidget(autoDetect, 5, 0, 1, 3);

        auto* invertDir = new QCheckBox("Invert tuning direction");
        invertDir->setChecked(settings.value("FlexControlInvertDir", "False").toString() == "True");
        m_flexControlInvertCheck = invertDir;
        connect(invertDir, &QCheckBox::toggled, this, [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("FlexControlInvertDir", on ? "True" : "False");
            s.save();
            emit serialSettingsChanged();
        });
        grid->addWidget(invertDir, 6, 0, 1, 3);

        // Host peripheral, not a radio capability -- see updateRadioCapabilityVisibility (#5778).
        // Visible by default as a child; never setVisible(true) before parenting.
        vbox->addWidget(group);
    }

    // ── HID / StreamDeck+ LCD button action mapping (#1510) ──────────────────
#ifdef HAVE_HIDAPI
    {
        auto* group = new QGroupBox("StreamDeck+ LCD Button Actions");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel(
            "Assign an action to each of the 8 LCD buttons. "
            "The button label updates on the device to match.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 4);

        static const struct { const char* id; const char* label; } kKeyActions[] = {
            {"None",             "None"},
            {"ToggleMox",        "Toggle TX (MOX)"},
            {"ToggleTune",       "Toggle Tune"},
            {"ToggleRit",        "Toggle RIT on/off"},
            {"ToggleXit",        "Toggle XIT on/off"},
            {"ClearRit",         "Clear RIT offset"},
            {"ClearXit",         "Clear XIT offset"},
            {"StepUp",           "Step Size Up"},
            {"StepDown",         "Step Size Down"},
            {"ToggleMute",       "Toggle Mute"},
            {"ToggleLock",       "Toggle Slice Lock"},
            {"ToggleApf",        "Toggle APF"},
            {"ToggleAgc",        "Cycle AGC Mode"},
            {"BandZoom",         "Toggle Band Zoom"},
            {"SegmentZoom",      "Toggle Segment Zoom"},
            {"NextSlice",        "Next Slice"},
            {"PrevSlice",        "Previous Slice"},
            {"VolumeUp",         "Volume Up (+5)"},
            {"VolumeDown",       "Volume Down (-5)"},
            {"SplitActiveSlice", "Toggle Split"},
            {"SplitMonitorTx",   "Monitor TX Frequency"},
        };

        // 8 keys laid out as 2 columns of 4
        for (int i = 0; i < 8; ++i) {
            const int row = (i % 4) + 1;
            const int col = (i / 4) * 2;

            grid->addWidget(new QLabel(QString("Key %1:").arg(i + 1)), row, col);

            auto* combo = new QComboBox;
            for (const auto& act : kKeyActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key    = QString("HidKeyAction%1").arg(i);
            const QString saved  = settings.value(key, QStringLiteral("None")).toString();
            const int     selIdx = combo->findData(saved);
            combo->setCurrentIndex(selIdx >= 0 ? selIdx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_hidKeyActionCombos[i] = combo;
            grid->addWidget(combo, row, col + 1);
        }
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);

        vbox->addWidget(group);
    }

    // ── HID Encoder — per-encoder action mapping (#1510) ─────────────────────
    {
        auto* group = new QGroupBox("HID Encoder / StreamDeck+ Encoders");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel(
            "Assign an action to each encoder dial. "
            "Single-encoder devices (RC-28, PowerMate, ShuttleXpress) use Encoder 1 only.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 3);

        static const struct { const char* id; const char* label; } kEncoderActions[] = {
            {"WheelFrequency",      "Tune Slice"},
            {"WheelRit",            "RIT (Receive Incremental Tuning)"},
            {"WheelXit",            "XIT (Transmit Incremental Tuning)"},
            {"WheelVolume",         "Master Volume"},
            {"WheelSliceAudio",     "Slice Audio Volume"},
            {"WheelHeadphoneVolume","Headphone Volume"},
            {"WheelAgcT",           "AGC Threshold"},
            {"WheelApf",            "APF Level"},
            {"WheelCwSpeed",        "CW Speed"},
            {"WheelPower",          "RF Power"},
            {"None",                "None"},
        };

        static const char* kEncoderDefaults[4] = {
            "WheelFrequency", "WheelRit", "WheelXit", "WheelVolume"
        };

        for (int i = 0; i < 4; ++i) {
            grid->addWidget(new QLabel(QString("Encoder %1:").arg(i + 1)), i + 1, 0);

            auto* combo = new QComboBox;
            for (const auto& act : kEncoderActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key = QString("HidEncoderAction%1").arg(i);
            const QString saved = settings.value(key, QString::fromLatin1(kEncoderDefaults[i])).toString();
            const int idx = combo->findData(saved);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_hidEncoderActionCombos[i] = combo;
            grid->addWidget(combo, i + 1, 1, 1, 2);
            grid->setColumnStretch(1, 1);
        }

        vbox->addWidget(group);
    }

    // Contour shuttle ring (#5928)
    {
        auto* group = new QGroupBox("Shuttle Ring (ShuttleXpress / ShuttlePro)");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel(
            "The spring-loaded outer ring tunes continuously while held: a small "
            "turn creeps, full deflection sweeps the band, letting go stops. "
            "Full deflection reaches the same sweep speed at each step size.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 3);

        // Tuning-like actions only: a held ring on RF power or volume is unsafe.
        static const struct { const char* id; const char* label; } kShuttleActions[] = {
            {"WheelFrequency", "Tune Slice"},
            {"WheelRit",       "RIT (Receive Incremental Tuning)"},
            {"WheelXit",       "XIT (Transmit Incremental Tuning)"},
            {"None",           "None"},
        };
        static const struct { const char* id; const char* label; } kShuttleSpeeds[] = {
            {"Slow",   "Slow"},
            {"Normal", "Normal"},
            {"Fast",   "Fast"},
        };

        auto addCombo = [&](int row, const QString& label, const auto& items,
                            const QString& field, const QString& dflt) {
            auto* fieldLabel = new QLabel(label);
            grid->addWidget(fieldLabel, row, 0);
            auto* combo = new GuardedComboBox;
            combo->setAccessibleName(QStringLiteral("Shuttle Ring ") + label.chopped(1));
            combo->setObjectName(QStringLiteral("shuttleRing") + field);
            fieldLabel->setBuddy(combo);
            for (const auto& it : items)
                combo->addItem(QString::fromLatin1(it.label), QString::fromLatin1(it.id));
            const int idx = combo->findData(HidEncoderManager::shuttleMappingField(field, dflt));
            combo->setCurrentIndex(idx >= 0 ? idx : 0);
            connect(combo, &QComboBox::currentIndexChanged, this, [combo, field](int) {
                HidEncoderManager::setShuttleMappingField(field, combo->currentData().toString());
            });
            grid->addWidget(combo, row, 1, 1, 2);
        };
        addCombo(1, "Action:", kShuttleActions, "action", "WheelFrequency");
        addCombo(2, "Speed:", kShuttleSpeeds, "speed", "Normal");
        grid->setColumnStretch(1, 1);

        vbox->addWidget(group);
    }

    // ── HID Encoder — per-encoder push-button action mapping (#1510) ─────────
    {
        auto* group = new QGroupBox("StreamDeck+ Encoder Push Actions");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel(
            "Action when each encoder dial is pressed. "
            "Defaults: Enc 1 = Cycle Tuning Step, Enc 2 = Toggle RIT, Enc 3 = Toggle XIT.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 3);

        static const struct { const char* id; const char* label; } kPushActions[] = {
            {"StepCycle",  "Cycle Tuning Step"},
            {"ToggleRit",  "Toggle RIT on/off"},
            {"ToggleXit",  "Toggle XIT on/off"},
            {"ToggleMox",  "Toggle TX (MOX)"},
            {"ToggleMute", "Toggle Mute"},
            {"ToggleLock", "Lock Slice"},
            {"None",       "None"},
        };

        static const char* kPushDefaults[4] = {
            "StepCycle", "ToggleRit", "ToggleXit", "None"
        };

        for (int i = 0; i < 4; ++i) {
            grid->addWidget(new QLabel(QString("Encoder %1 push:").arg(i + 1)), i + 1, 0);

            auto* combo = new QComboBox;
            for (const auto& act : kPushActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key = QString("HidEncoderPushAction%1").arg(i);
            const QString saved = settings.value(key, QString::fromLatin1(kPushDefaults[i])).toString();
            const int idx = combo->findData(saved);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_hidEncoderPushActionCombos[i] = combo;
            grid->addWidget(combo, i + 1, 1, 1, 2);
            grid->setColumnStretch(1, 1);
        }

        vbox->addWidget(group);
    }

    // --- TMate 2 device actions, encoders, and backlight ---------------------
    {
        auto* group = new QGroupBox("TMate 2 Key Actions");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel("Assign actions to the six TMate 2 function keys.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 4);

        static const struct { const char* id; const char* label; } kTMate2KeyActions[] = {
            {"None",             "None"},
            {"ToggleMox",        "Toggle TX (MOX)"},
            {"ToggleTune",       "Toggle Tune"},
            {"ToggleRit",        "Toggle RIT on/off"},
            {"ToggleXit",        "Toggle XIT on/off"},
            {"ClearRit",         "Clear RIT offset"},
            {"ClearXit",         "Clear XIT offset"},
            {"StepUp",           "Step Size Up"},
            {"StepDown",         "Step Size Down"},
            {"ToggleMute",       "Toggle Mute"},
            {"ToggleLock",       "Toggle Slice Lock"},
            {"ToggleApf",        "Toggle APF"},
            {"ToggleAgc",        "Cycle AGC Mode"},
            {"BandZoom",         "Toggle Band Zoom"},
            {"SegmentZoom",      "Toggle Segment Zoom"},
            {"NextSlice",        "Next Slice"},
            {"PrevSlice",        "Previous Slice"},
            {"VolumeUp",         "Volume Up (+5)"},
            {"VolumeDown",       "Volume Down (-5)"},
            {"SplitActiveSlice", "Toggle Split"},
            {"SplitMonitorTx",   "Monitor TX Frequency"},
        };

        static const char* kTMate2KeyDefaults[6] = {
            "ToggleMox", "ToggleAgc", "BandZoom", "ToggleApf", "ToggleMute", "ToggleRit"
        };

        for (int i = 0; i < 6; ++i) {
            const int row = (i % 3) + 1;
            const int col = (i / 3) * 2;
            grid->addWidget(new QLabel(QString("F%1:").arg(i + 1)), row, col);

            auto* combo = new QComboBox;
            for (const auto& act : kTMate2KeyActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key = QString("TMate2KeyAction%1").arg(i);
            const QString saved = settings.value(
                key, QString::fromLatin1(kTMate2KeyDefaults[i])).toString();
            const int idx = combo->findData(saved);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_tmate2KeyActionCombos[i] = combo;
            grid->addWidget(combo, row, col + 1);
        }
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);

        vbox->addWidget(group);
    }

    {
        auto* group = new QGroupBox("TMate 2 Encoder Actions");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel("Assign actions to the three TMate 2 encoder dials.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 3);

        static const struct { const char* id; const char* label; } kTMate2EncoderActions[] = {
            {"WheelFrequency",      "Tune Slice"},
            {"WheelRit",            "RIT (Receive Incremental Tuning)"},
            {"WheelXit",            "XIT (Transmit Incremental Tuning)"},
            {"WheelVolume",         "Master Volume"},
            {"WheelSliceAudio",     "Slice Audio Volume"},
            {"WheelHeadphoneVolume","Headphone Volume"},
            {"WheelAgcT",           "AGC Threshold"},
            {"WheelApf",            "APF Level"},
            {"WheelCwSpeed",        "CW Speed"},
            {"WheelPower",          "RF Power"},
            {"None",                "None"},
        };

        static const char* kTMate2EncoderDefaults[3] = {
            "WheelFrequency", "WheelRit", "WheelXit"
        };

        for (int i = 0; i < 3; ++i) {
            grid->addWidget(new QLabel(QString("Encoder %1:").arg(i + 1)), i + 1, 0);

            auto* combo = new QComboBox;
            for (const auto& act : kTMate2EncoderActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key = QString("TMate2EncoderAction%1").arg(i);
            const QString saved = settings.value(
                key, QString::fromLatin1(kTMate2EncoderDefaults[i])).toString();
            const int idx = combo->findData(saved);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_tmate2EncoderActionCombos[i] = combo;
            grid->addWidget(combo, i + 1, 1, 1, 2);
            grid->setColumnStretch(1, 1);
        }

        vbox->addWidget(group);
    }

    {
        auto* group = new QGroupBox("TMate 2 Encoder Push Actions");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel("Action when each TMate 2 encoder is pressed.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 3);

        static const struct { const char* id; const char* label; } kTMate2PushActions[] = {
            {"StepCycle",  "Cycle Tuning Step"},
            {"ToggleRit",  "Toggle RIT on/off"},
            {"ToggleXit",  "Toggle XIT on/off"},
            {"ToggleMox",  "Toggle TX (MOX)"},
            {"ToggleMute", "Toggle Mute"},
            {"ToggleLock", "Lock Slice"},
            {"None",       "None"},
        };

        static const char* kTMate2PushDefaults[3] = {
            "StepCycle", "ToggleRit", "ToggleXit"
        };

        for (int i = 0; i < 3; ++i) {
            grid->addWidget(new QLabel(QString("Encoder %1 push:").arg(i + 1)), i + 1, 0);

            auto* combo = new QComboBox;
            for (const auto& act : kTMate2PushActions)
                combo->addItem(QString::fromLatin1(act.label), QString::fromLatin1(act.id));

            const QString key = QString("TMate2PushAction%1").arg(i);
            const QString saved = settings.value(
                key, QString::fromLatin1(kTMate2PushDefaults[i])).toString();
            const int idx = combo->findData(saved);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);

            connect(combo, &QComboBox::currentIndexChanged, this, [combo, key, this](int) {
                auto& s = AppSettings::instance();
                s.setValue(key, combo->currentData().toString());
                s.save();
                emit serialSettingsChanged();
            });

            m_tmate2EncoderPushActionCombos[i] = combo;
            grid->addWidget(combo, i + 1, 1, 1, 2);
            grid->setColumnStretch(1, 1);
        }

        vbox->addWidget(group);
    }

    {
        auto* group = new QGroupBox("TMate 2 Display");
        auto* grid = new QGridLayout(group);
        grid->setSpacing(6);

        auto* note = new QLabel(
            "Backlight colors and temporary display feedback. "
            "Overlay duration controls how long changed values are shown on the TMate 2 LCD.");
        note->setWordWrap(true);
        setTone(note, Tone::Hint);
        grid->addWidget(note, 0, 0, 1, 7);

        static const struct {
            const char* rowLabel;
            const char* rKey; const char* gKey; const char* bKey;
            const char* rDflt; const char* gDflt; const char* bDflt;
            int spinOffset;
        } kRows[2] = {
            {"RX backlight:", "TMate2BacklightR",   "TMate2BacklightG",   "TMate2BacklightB",
                              "0",                  "50",                 "255", 0},
            {"TX backlight:", "TMate2TxBacklightR", "TMate2TxBacklightG", "TMate2TxBacklightB",
                              "255",                "30",                 "0",   3},
        };

        static const char* kLabels[3] = {"R:", "G:", "B:"};
        for (int row = 0; row < 2; ++row) {
            auto* rowLbl = new QLabel(QString::fromLatin1(kRows[row].rowLabel));
            applyLabelStyle(rowLbl);
            grid->addWidget(rowLbl, row + 1, 0);
            const char* keys[3] = {kRows[row].rKey, kRows[row].gKey, kRows[row].bKey};
            const char* dflts[3] = {kRows[row].rDflt, kRows[row].gDflt, kRows[row].bDflt};
            for (int ch = 0; ch < 3; ++ch) {
                auto* lbl = new QLabel(QString::fromLatin1(kLabels[ch]));
                applyLabelStyle(lbl);
                grid->addWidget(lbl, row + 1, 1 + ch * 2);

                auto* spin = new QSpinBox;
                spin->setRange(0, 255);
                spin->setValue(settings.value(keys[ch], dflts[ch]).toInt());
                // 0–255: three digits and the steppers.
                spin->setFixedWidth(76);
                grid->addWidget(spin, row + 1, 2 + ch * 2);
                m_tmate2BacklightSpins[kRows[row].spinOffset + ch] = spin;

                const QString key = QString::fromLatin1(keys[ch]);
                connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                        this, [this, key](int val) {
                    auto& s = AppSettings::instance();
                    s.setValue(key, QString::number(val));
                    s.save();
                    emit serialSettingsChanged();
                });
            }
        }

        auto addTimingSpin = [&](int row, const QString& label, const QString& key,
                                 int dflt, int min, int max, int step) -> QSpinBox* {
            auto* lbl = new QLabel(label);
            applyLabelStyle(lbl);
            grid->addWidget(lbl, row, 0, 1, 2);

            auto* spin = new QSpinBox;
            spin->setRange(min, max);
            spin->setSingleStep(step);
            spin->setSuffix(" ms");
            spin->setValue(settings.value(key, QString::number(dflt)).toInt());
            spin->setFixedWidth(120);
            grid->addWidget(spin, row, 2, 1, 2, Qt::AlignLeft);

            connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                    this, [this, key](int val) {
                auto& s = AppSettings::instance();
                s.setValue(key, QString::number(val));
                s.save();
                emit serialSettingsChanged();
            });
            return spin;
        };

        m_tmate2OverlayDurationSpin = addTimingSpin(
            3, "Overlay duration:", "TMate2OverlayDurationMs", 1500, 100, 10000, 100);
        m_tmate2UserInteractionTimeoutSpin = addTimingSpin(
            4, "User interaction timeout:", "TMate2UserInteractionTimeoutMs", 2000, 0, 60000, 100);

        // The fields keep their widths; the group's spare width is at its end.
        grid->setColumnStretch(7, 1);

        vbox->addWidget(group);
    }

#endif

    vbox->addStretch();
    return page;
}
#endif



// ─── Peripherals tab — manual IP connect for TGXL, PGXL, AG (#914) ───────────

namespace {
std::function<bool(const QString&, const QString&)>& removalConfirmationHook()
{
    static std::function<bool(const QString&, const QString&)> hook;
    return hook;
}
} // namespace

void RadioSetupDialog::setRemovalConfirmationHookForTest(
    std::function<bool(const QString&, const QString&)> hook)
{
    removalConfirmationHook() = std::move(hook);
}

bool RadioSetupDialog::confirmPeripheralRemoval(const QString& label, const QString& toggleLabel)
{
    // Only the network devices with an authorization code have a toggle.
    const QString text = toggleLabel.isEmpty()
        ? tr("Remove %1?\n\n"
             "This disconnects it and clears its saved connection settings.").arg(label)
        : tr("Remove %1?\n\n"
             "This disconnects it and clears its saved connection settings and any stored "
             "authorization code. \"%2\" returns to its default (on).\n\n"
             "Remove does not stop discovery: a device the radio or your network reports may "
             "connect again. To keep a device from connecting by itself, leave it in the list "
             "and turn off %2 instead.").arg(label, toggleLabel);
    if (const auto& hook = removalConfirmationHook()) {
        return hook(label, text);
    }
    const QPointer<RadioSetupDialog> self(this);
    ScopedChildWidget<QMessageBox> boxOwner(
        QMessageBox::Warning, tr("Remove %1").arg(label), text,
        QMessageBox::Ok | QMessageBox::Cancel, this);
    boxOwner.get()->setObjectName(QStringLiteral("peripheralRemoveConfirmation"));
    boxOwner.get()->setDefaultButton(QMessageBox::Cancel);
    boxOwner.get()->button(QMessageBox::Ok)->setText(tr("Remove"));
    const int ret = boxOwner.get()->exec();
    return self && boxOwner && ret == QMessageBox::Ok;
}

// Build 524 (operator, 19.11: "open the device settings so that no horizontal
// scrolling is needed"). The dialog's width is fixed (960); a page whose
// content needs more got a horizontal scroll bar. The width now grows by what
// the page shown lacks (never past the screen), and does not shrink again.
void RadioSetupDialog::fitWidthToCurrentPage()
{
    if (!m_pages || !isVisible())
        return;
    QWidget* current = m_pages->currentWidget();
    if (!current)
        return;
    auto* scroll = qobject_cast<QScrollArea*>(current);
    if (!scroll)
        scroll = current->findChild<QScrollArea*>();
    if (!scroll || !scroll->widget() || !scroll->viewport())
        return;
    const int need = scroll->widget()->minimumSizeHint().width();
    const int have = scroll->viewport()->width();
    if (need <= have)
        return;
    int target = width() + (need - have);
    if (const QScreen* scr = screen())
        target = std::min(target, scr->availableGeometry().width());
    if (target > width())
        setFixedWidth(target);
}

void RadioSetupDialog::buildDeferredTab(int index)
{
    auto it = m_deferredBuilders.find(index);
    if (it == m_deferredBuilders.end())
        return;                             // already built or out of range

    QWidget* placeholder = m_pages->widget(index);
    QWidget* content = it.value()();        // run the real builder
    auto* lay = new QVBoxLayout(placeholder);
    lay->setContentsMargins(0, 0, 0, 0);
    // Wrap in a scroll area so tall tabs (Themes, Audio, Filters,
    // Peripherals on small / high-DPI displays) become scrollable instead
    // of forcing the dialog past the screen edge (#3345).
    lay->addWidget(wrapTabInScrollArea(content));
    m_deferredBuilders.erase(it);           // build only once
}

void RadioSetupDialog::selectTab(const QString& tabName)
{
    if (!m_navigation) {
        return;
    }

    static const QHash<QString, QString> kLegacyPageNames = {
        {QStringLiteral("TX"), QStringLiteral("Transmit")},
        {QStringLiteral("RX"), QStringLiteral("Receive")},
        {QStringLiteral("Phone/CW"), QStringLiteral("Phone & CW")},
        {QStringLiteral("XVTR"), QStringLiteral("Transverters")},
        {QStringLiteral("Themes"), QStringLiteral("Appearance & Behavior")},
        {QStringLiteral("QRZ"), QStringLiteral("QRZ & Callsigns")},
        {QStringLiteral("Serial"), QStringLiteral("Serial & Controllers")}
    };
    const QString pageName = kLegacyPageNames.value(tabName, tabName);
    const int index = m_pageIndexes.value(pageName, -1);
    if (QTreeWidgetItem* item = m_pageItems.value(index, nullptr)) {
        if (!isCapabilityPageAvailable(item)) {
            return;
        }
        if (isGpsPage(item) && !isGpsSetupAvailable()) {
            return;
        }
        m_navigation->setCurrentItem(item);
        m_navigation->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    }
}

void RadioSetupDialog::revealFlexControlSettings()
{
    // No capability check: the knob is a host serial device (#5778).
    selectTab(QStringLiteral("Serial & Controllers"));
    if (!m_flexControlGroup) {
        return;
    }
    // selectTab() just switched (and, on first visit, built) the page on
    // this call stack, but the scroll area it's wrapped in (#3345) hasn't
    // laid out yet — ensureWidgetVisible() against stale/zero geometry is a
    // no-op. Defer one event-loop turn so layout has actually happened.
    QPointer<QGroupBox> group = m_flexControlGroup;
    QTimer::singleShot(0, this, [group] {
        if (!group) {
            return;
        }
        // The group lives inside the tab's content widget, which
        // wrapTabInScrollArea() set as the QScrollArea's viewport child —
        // walk up the parent chain to find that enclosing scroll area.
        for (QWidget* w = group->parentWidget(); w; w = w->parentWidget()) {
            if (auto* area = qobject_cast<QScrollArea*>(w)) {
                QWidget* content = area->widget();
                if (!content) {
                    return;
                }
                // Deliberately not ensureWidgetVisible(): it *centers* a
                // widget taller than the viewport, and the FlexControl
                // Tuning Knob group (~450-480px) is tall enough that at the
                // dialog's 960x680 floor, centering pushes the group's own
                // title and Status row above the top edge — the opposite of
                // what "reveal" should do. Scroll its top edge into view
                // directly instead (PR #5157 review).
                const int y = group->mapTo(content, QPoint(0, 0)).y();
                area->verticalScrollBar()->setValue(qMax(0, y - 8));
                return;
            }
        }
    });
}

void RadioSetupDialog::refreshFlexControlButtonActions()
{
    auto& settings = AppSettings::instance();
    for (auto it = m_flexControlActionCombos.begin();
         it != m_flexControlActionCombos.end(); ++it) {
        auto* combo = it.value();
        if (!combo)
            continue;
        const QString fallback = m_flexControlActionDefaults.value(it.key(), QStringLiteral("None"));
        const QString saved = settings.value(it.key(), fallback).toString();
        const int idx = combo->findText(saved);
        if (idx < 0)
            continue;
        const QSignalBlocker blocker(combo);
        combo->setCurrentIndex(idx);
    }
    if (m_flexControlInvertCheck) {
        const bool inverted =
            settings.value("FlexControlInvertDir", "False").toString() == "True";
        const QSignalBlocker blocker(m_flexControlInvertCheck);
        m_flexControlInvertCheck->setChecked(inverted);
    }
}

void RadioSetupDialog::setFlexControlConnectionStatus(bool connected, const QString& port)
{
    if (m_flexControlStatusLabel) {
        if (connected) {
            const QString displayPort = port.isEmpty()
                ? AppSettings::instance().value("FlexControlPort").toString()
                : port;
            m_flexControlStatusLabel->setText(QString("Connected (%1)").arg(displayPort));
            setTone(m_flexControlStatusLabel, Tone::Ok);
        } else {
            m_flexControlStatusLabel->setText("Not detected");
            setTone(m_flexControlStatusLabel, Tone::Hint);
        }
    }
    if (m_flexControlCloseButton)
        m_flexControlCloseButton->setEnabled(connected);
    if (m_flexControlDetectButton)
        m_flexControlDetectButton->setEnabled(!connected);
}

void RadioSetupDialog::reportAutomationBridgeStartResult(bool ok)
{
    if (!m_automationBridgeBtn) {
        return;  // the Network tab has not been built
    }
    if (AutomationBridgeSettings::envForced()) {
        // The toggle is disabled and captioned "forced on" in this case, and
        // the saved opt-in was not touched; repainting it Disabled would
        // contradict both. The failure is in the log and the status bar.
        return;
    }
    const bool wasEnabled = m_automationBridgeBtn->isChecked();
    {
        // MainWindow owns persistence and rejects stale callbacks. Reconcile
        // even a dialog reopened during the pending read, whose initial toggle
        // still reflects the old setting. Do not emit a second start/stop.
        const QSignalBlocker blocker(m_automationBridgeBtn);
        m_automationBridgeBtn->setChecked(ok);
        m_automationBridgeBtn->setText(ok ? "Enabled" : "Disabled");
    }
    if (ok || !wasEnabled || !isVisible()) {
        return;
    }
    // Do not blame a sibling instance: AutomationServer::start() unlinks a
    // stale socket before listening, so on Unix a shared name is taken over,
    // not refused. What reaches here is a path-length or permission failure,
    // and the server already logged errorString().
    QMessageBox::warning(this, QStringLiteral("Agent Automation (MCP)"),
        QStringLiteral(
            "The automation bridge could not bind its socket — see the "
            "application log for the reason.\n\n"
            "MCP clients will not be able to connect. The toggle has been "
            "turned back off."));
}

// ── UI Enhancements tab ───────────────────────────────────────────────────────

QWidget* RadioSetupDialog::buildUiEnhancementsTab()
{
    // A swatch: the slice's own color, in a canon hairline.
    static const QString kBtnBase =
        "QPushButton { border: 1px solid {{color.canon.lineHi}}; border-radius: 3px; "
        "font-weight: bold; font-size: 13px; min-width: 36px; min-height: 36px; }"
        "QPushButton:hover { border: 2px solid {{color.canon.cyan}}; }";

    auto* page = new QWidget;
    auto* vbox = new QVBoxLayout(page);
    vbox->setSpacing(12);
    vbox->setContentsMargins(16, 16, 16, 16);

    // Slice letter display (#2606). "Global" (default): letters follow the
    // radio's global slot ('A' = slot 0) so Multi-Flex operators see which
    // slots are used. "RadioIndexed": the radio's per-client letter (as
    // SmartSDR) with the global slot as a subscript. Display only; IDs in
    // commands, settings keys and routing stay global.
    {
        auto* letterGrp = new QGroupBox("Slice Letter Display");
        auto* letterLayout = new QVBoxLayout(letterGrp);
        letterLayout->setSpacing(8);

        auto* radioRow = new QHBoxLayout;
        auto* globalRadio = new QRadioButton("Global slot index (A=0, B=1, …)");
        auto* radioIdxRadio =
            new QRadioButton("Radio-assigned letter with global subscript (A₂)");
        radioRow->addWidget(globalRadio);
        radioRow->addWidget(radioIdxRadio);
        radioRow->addStretch();
        letterLayout->addLayout(radioRow);

        auto* letterDesc = new QLabel(
            "Choose how slice letters are rendered in badges, faders, and "
            "applet labels. Multi-Flex sessions with multiple clients only: "
            "Radio-assigned letters match SmartSDR's behavior; the global "
            "subscript preserves which physical slot you're on.");
        setTone(letterDesc, Tone::Hint);
        letterDesc->setWordWrap(true);
        letterLayout->addWidget(letterDesc);

        auto& s = AppSettings::instance();
        const QString current =
            s.value("SliceLetterDisplay", "Global").toString();
        (current == "RadioIndexed" ? radioIdxRadio : globalRadio)->setChecked(true);

        auto saveLetterMode = [this](const QString& mode) {
            auto& s = AppSettings::instance();
            s.setValue("SliceLetterDisplay", mode);
            s.save();
            // Push a refresh through anything that paints a slice letter
            // — the active slice path's syncFromSlice() pulls.  Cheapest
            // broad-stroke: re-emit currentSliceChanged so the model
            // listeners reapply via their existing slots.
            emit sliceLetterDisplayModeChanged();
        };
        connect(globalRadio, &QRadioButton::toggled, this, [saveLetterMode](bool on) {
            if (on) saveLetterMode("Global");
        });
        connect(radioIdxRadio, &QRadioButton::toggled, this, [saveLetterMode](bool on) {
            if (on) saveLetterMode("RadioIndexed");
        });

        vbox->addWidget(letterGrp);
    }

    // ── Slice color group ────────────────────────────────────────────────────
    auto* grp = new QGroupBox("Slice Colors");
    auto* grpLayout = new QVBoxLayout(grp);
    grpLayout->setSpacing(10);

    auto* modeLayout = new QHBoxLayout;
    auto* defaultsRadio = new QRadioButton("Use Aether defaults");
    auto* customRadio   = new QRadioButton("Custom colors");
    modeLayout->addWidget(defaultsRadio);
    modeLayout->addWidget(customRadio);
    modeLayout->addStretch();
    grpLayout->addLayout(modeLayout);

    auto* desc = new QLabel(
        "Customize the color used for each slice marker, filter band, and badge.");
    setTone(desc, Tone::Hint);
    desc->setWordWrap(true);
    grpLayout->addWidget(desc);

    // Grid of 8 color buttons (A–H)
    auto* colorGrid = new QHBoxLayout;
    colorGrid->setSpacing(8);

    static const char kLetters[] = "ABCDEFGH";
    // One button per slice; holds the current color as its background.
    QVector<QPushButton*> colorBtns;
    for (int i = 0; i < AetherSDR::kSliceColorCount; ++i) {
        auto* col = new QVBoxLayout;
        col->setSpacing(4);

        // The swatch carries its own letter; no caption above it.
        auto* btn = new QPushButton(QString(kLetters[i]));
        ThemeManager::instance().applyStyleSheet(btn, kBtnBase);
        colorBtns.append(btn);

        col->addWidget(btn);
        colorGrid->addLayout(col);
    }
    colorGrid->addStretch();
    grpLayout->addLayout(colorGrid);

    // Reset-all button
    auto* resetRow = new QHBoxLayout;
    auto* resetBtn = new QPushButton("Reset All to Defaults");
    resetRow->addWidget(resetBtn);
    resetRow->addStretch();
    grpLayout->addLayout(resetRow);

    vbox->addWidget(grp);

    // ── Helpers (capture manager by pointer, buttons by value) ────────────────
    SliceColorManager* pMgr = &SliceColorManager::instance();

    // Updates a single button's background to reflect current color.
    auto applyBtnColor = [pMgr, colorBtns](int idx) mutable {
        QColor c = pMgr->activeColor(idx);
        bool light = (c.red() * 299 + c.green() * 587 + c.blue() * 114) > 128000;
        QString textColor = light ? "#000000" : "#ffffff";
        ThemeManager::instance().applyStyleSheet(colorBtns[idx],
            kBtnBase +
            QStringLiteral("QPushButton { background: %1; color: %2; }")
                .arg(c.name(), textColor));
    };

    auto refreshAllBtns = [applyBtnColor]() mutable {
        for (int i = 0; i < AetherSDR::kSliceColorCount; ++i)
            applyBtnColor(i);
    };

    auto syncModeRadios = [defaultsRadio, customRadio, colorBtns](bool custom) mutable {
        defaultsRadio->blockSignals(true);
        customRadio->blockSignals(true);
        defaultsRadio->setChecked(!custom);
        customRadio->setChecked(custom);
        defaultsRadio->blockSignals(false);
        customRadio->blockSignals(false);
        for (QPushButton* b : colorBtns)
            b->setEnabled(custom);
    };

    // ── Initial state ─────────────────────────────────────────────────────────
    syncModeRadios(pMgr->useCustomColors());
    refreshAllBtns();

    // ── Signals ───────────────────────────────────────────────────────────────
    connect(defaultsRadio, &QRadioButton::toggled, page,
            [pMgr, syncModeRadios, refreshAllBtns](bool checked) mutable {
        if (!checked) return;
        pMgr->setUseCustomColors(false);
        syncModeRadios(false);
        refreshAllBtns();
    });

    connect(customRadio, &QRadioButton::toggled, page,
            [pMgr, syncModeRadios, refreshAllBtns](bool checked) mutable {
        if (!checked) return;
        pMgr->setUseCustomColors(true);
        syncModeRadios(true);
        refreshAllBtns();
    });

    for (int i = 0; i < AetherSDR::kSliceColorCount; ++i) {
        connect(colorBtns[i], &QPushButton::clicked, page,
                [i, pMgr, applyBtnColor, page]() mutable {
            const QPointer<QWidget> pageGuard(page);
            const QPointer<SliceColorManager> mgr(pMgr);
            QColor initial = pMgr->customColor(i);
            QColor chosen = QColorDialog::getColor(initial, page,
                                                   QStringLiteral("Slice %1 Color")
                                                       .arg(QChar('A' + i)));
            if (!pageGuard || !mgr || !chosen.isValid()) {
                return;
            }
            mgr->setCustomColor(i, chosen);
            applyBtnColor(i);
        });
    }

    connect(resetBtn, &QPushButton::clicked, page,
            [pMgr, refreshAllBtns]() mutable {
        for (int i = 0; i < AetherSDR::kSliceColorCount; ++i)
            pMgr->resetToDefault(i);
        refreshAllBtns();
    });

    // Sync button backgrounds when another widget changes a color
    connect(pMgr, &SliceColorManager::colorsChanged, page,
            [syncModeRadios, refreshAllBtns, pMgr]() mutable {
        syncModeRadios(pMgr->useCustomColors());
        refreshAllBtns();
    });

    // ── Single-click delay group (#3009) ────────────────────────────────────
    // Several widgets (slice-mute button, RX chain stages, waveform widgets)
    // defer the single-click action by this interval so a double click can
    // override it.  Default is the platform's QApplication::doubleClickInterval
    // (typically 400 ms on Linux, 500 ms on Windows).  Power users who never
    // double-click can set this to 0 for instant single-click response;
    // double-click affordances become unreachable in that case but the
    // mute-all keyboard shortcut still works for the most common use.
    {
        auto* clickGrp = new QGroupBox("Single-Click Delay");
        auto* clickLayout = new QVBoxLayout(clickGrp);
        clickLayout->setSpacing(8);

        auto* row = new QHBoxLayout;
        row->setSpacing(8);

        auto* clickLabel = new QLabel("Delay (ms):");
        setTone(clickLabel, Tone::Caption);
        row->addWidget(clickLabel);

        auto& s = AppSettings::instance();
        const int platformDefault = QApplication::doubleClickInterval();
        const int current = s.value("ClickDiscriminationIntervalMs",
                                     platformDefault).toInt();

        auto* clickSpin = new QSpinBox;
        clickSpin->setRange(0, 1000);
        clickSpin->setSingleStep(50);
        clickSpin->setSuffix(" ms");
        clickSpin->setValue(qBound(0, current, 1000));
        clickSpin->setFixedWidth(110);
        row->addWidget(clickSpin);

        auto* resetBtn = new QPushButton("Reset");
        resetBtn->setToolTip(QString("Reset to platform default (%1 ms)")
                             .arg(platformDefault));
        row->addWidget(resetBtn);

        row->addStretch();
        clickLayout->addLayout(row);

        auto* clickDesc = new QLabel(QString(
            "Time AetherSDR waits after a single click on a widget that "
            "also has a double-click action (e.g. the slice mute button) "
            "before firing the single-click. The platform default is "
            "%1 ms. Set to 0 to fire single-click actions instantly — "
            "this also disables the double-click affordances on those "
            "widgets.").arg(platformDefault));
        setTone(clickDesc, Tone::Hint);
        clickDesc->setWordWrap(true);
        clickLayout->addWidget(clickDesc);

        connect(clickSpin, QOverload<int>::of(&QSpinBox::valueChanged),
                this, [](int v) {
            auto& s = AppSettings::instance();
            s.setValue("ClickDiscriminationIntervalMs", QString::number(v));
            s.save();
        });
        connect(resetBtn, &QPushButton::clicked, this,
                [clickSpin, platformDefault]() {
            clickSpin->setValue(platformDefault);
            // valueChanged handler above persists the value.
        });

        vbox->addWidget(clickGrp);
    }

    // ── Mouse wheel group (#3302) ───────────────────────────────────────────
    // Trackball / inverted-scroll users (and parity with Thetis / KE9NS) get
    // a single checkbox that reverses the wheel direction for frequency
    // tuning.  Reading is per-event in the wheel handlers, so this takes
    // effect immediately with no signal plumbing.  The Ctrl+wheel bandwidth
    // zoom on the panadapter is intentionally not reversed.
    {
        auto* wheelGrp = new QGroupBox("Mouse Wheel");
        auto* wheelLayout = new QVBoxLayout(wheelGrp);
        wheelLayout->setSpacing(8);

        auto* reverseChk = new QCheckBox("Reverse mouse-wheel tuning direction");
        {
            auto& s = AppSettings::instance();
            reverseChk->setChecked(s.value("ReverseMouseWheel", false).toBool());
        }
        wheelLayout->addWidget(reverseChk);

        auto* wheelDesc = new QLabel(
            "When enabled, scrolling the wheel up tunes the frequency down "
            "(and vice versa). Useful for trackballs and any pointer where "
            "the natural scroll direction feels inverted. Affects the VFO "
            "frequency display and the panadapter / waterfall; the "
            "Ctrl+wheel bandwidth zoom is not reversed.");
        setTone(wheelDesc, Tone::Hint);
        wheelDesc->setWordWrap(true);
        wheelLayout->addWidget(wheelDesc);

        connect(reverseChk, &QCheckBox::toggled, this, [](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("ReverseMouseWheel", on);
            s.save();
        });

        vbox->addWidget(wheelGrp);
    }

    // The page's slack goes under its last group, not between two of them.
    vbox->addStretch();
    return page;
}

QWidget* RadioSetupDialog::buildSmartLinkTab()
{
    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951): Pinned Certificates panel.
    // Lists every SmartLink host this client has TOFU-pinned a cert
    // fingerprint for, when it was pinned, and lets the operator
    // forget individual pins or clear the whole cache. Used when the
    // operator deliberately rotates a radio's cert (firmware update,
    // hardware replacement) and wants the next connect to re-pin
    // silently instead of triggering the mismatch dialog.

    auto* page = new QWidget;
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto* grp = new QGroupBox("Pinned SmartLink Certificates");
    auto* grpLay = new QVBoxLayout(grp);
    grpLay->setSpacing(8);

    auto* desc = new QLabel(
        "AetherSDR pins each SmartLink radio's TLS certificate the first "
        "time you connect (trust-on-first-use). Subsequent connects "
        "compare against the pin; a mismatch shows a warning dialog and "
        "pauses the connection until you accept or reject it.\n\n"
        "Forget a pin when you deliberately change a radio's certificate "
        "(firmware update, hardware replacement) so the next connect can "
        "re-pin silently. See GHSA-wfx7-w6p8-4jr2 for the threat model.");
    setTone(desc, Tone::Hint);
    desc->setWordWrap(true);
    grpLay->addWidget(desc);

    auto* table = new QTableWidget(0, 3, grp);
    m_pinnedCertsTable = table;
    table->setHorizontalHeaderLabels({"Host", "SHA-256 Fingerprint", "Pinned"});
    table->horizontalHeader()->setStretchLastSection(false);
    table->horizontalHeader()->setSectionResizeMode(
        0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(
        1, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(
        2, QHeaderView::ResizeToContents);
    table->verticalHeader()->setVisible(false);
    // Headings sit over the start of their column, as the cells do.
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    grpLay->addWidget(table);

    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    auto* forgetSel = new QPushButton("Forget Selected");
    auto* forgetAll = new QPushButton("Forget All");
    btnRow->addWidget(forgetSel);
    btnRow->addStretch();
    btnRow->addWidget(forgetAll);
    grpLay->addLayout(btnRow);

    connect(forgetSel, &QPushButton::clicked, this, [this, table]() {
        const int row = table->currentRow();
        if (row < 0) return;
        auto* item = table->item(row, 0);
        if (!item) return;
        const QString host = item->text();
        WanCertCache::forgetPinnedCert(host);
        refreshPinnedCertsTable();
    });

    connect(forgetAll, &QPushButton::clicked, this, [this]() {
        const QPointer<RadioSetupDialog> self(this);
        ScopedChildWidget<QMessageBox> boxOwner(
            QMessageBox::Question, tr("Forget all SmartLink certificates"),
            tr("Clear every pinned SmartLink cert fingerprint?\n\n"
               "Next connect to each radio will silently re-pin "
               "whatever certificate it presents (no mismatch warning)."),
            QMessageBox::Yes | QMessageBox::No, this);
        const int reply = boxOwner.get()->exec();
        if (!self || !boxOwner || reply != QMessageBox::Yes) {
            return;
        }
        WanCertCache::forgetAllPinnedCerts();
        self->refreshPinnedCertsTable();
    });

    root->addWidget(grp);
    root->addStretch();

    refreshPinnedCertsTable();
    return page;
}

void RadioSetupDialog::refreshPinnedCertsTable()
{
    if (!m_pinnedCertsTable) return;
    const QVector<PinnedCertInfo> pins = WanCertCache::listPinnedCerts();
    m_pinnedCertsTable->setRowCount(pins.size());
    for (int i = 0; i < pins.size(); ++i) {
        const PinnedCertInfo& pin = pins.at(i);
        m_pinnedCertsTable->setItem(i, 0, new QTableWidgetItem(pin.host));
        // Use a monospace cell for the fingerprint so the hex aligns.
        auto* fpItem = new QTableWidgetItem(pin.fingerprintHex);
        QFont mono("monospace");
        fpItem->setFont(mono);
        fpItem->setToolTip(pin.fingerprintHex);
        m_pinnedCertsTable->setItem(i, 1, fpItem);
        const QString when = pin.pinnedAtIso.isEmpty()
            ? QStringLiteral("(pre-phase 2)")
            : pin.pinnedAtIso.left(10);   // YYYY-MM-DD
        m_pinnedCertsTable->setItem(i, 2, new QTableWidgetItem(when));
    }
}

QWidget* RadioSetupDialog::buildQrzTab()
{
    auto* page = new QWidget;
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto& svc = CallsignLookupService::instance();

    // ---- Account group -------------------------------------------------
    auto* acct = new QGroupBox("QRZ.com Account");
    auto* acctLay = new QVBoxLayout(acct);
    acctLay->setSpacing(8);

    auto* desc = new QLabel(
        "AetherSDR uses your QRZ.com account to look up station details — "
        "name, location, grid, and photo — for callsigns heard in the CW "
        "decoder and entered in View → Callsign Lookup. Enable View → Show live CW "
        "contacts to see decoded stations in a separate window. An XML Logbook Data "
        "subscription returns full details; a free account returns limited "
        "fields. Your password is stored in the operating system keychain, "
        "never in the settings file.");
    setTone(desc, Tone::Hint);
    desc->setWordWrap(true);
    acctLay->addWidget(desc);

    auto* enableCheck = new QCheckBox("Enable QRZ callsign lookups");
    enableCheck->setObjectName("qrzEnableCheck");
    enableCheck->setAccessibleName("Enable QRZ callsign lookups");
    enableCheck->setChecked(QrzLookupSettings::enabled());
    connect(enableCheck, &QCheckBox::toggled, this, [](bool on) {
        QrzLookupSettings::setEnabled(on);
        CallsignLookupService::instance().reloadConfiguration();
    });
    acctLay->addWidget(enableCheck);

    auto* grid = new QGridLayout;
    grid->setSpacing(8);

    auto* userLbl = new QLabel("Username (callsign):");
    applyLabelStyle(userLbl);
    grid->addWidget(userLbl, 0, 0);
    auto* userEdit = new QLineEdit(QrzLookupSettings::username());
    userEdit->setObjectName("qrzUsernameEdit");
    userEdit->setAccessibleName("QRZ username");
    userEdit->setMaxLength(64);
    grid->addWidget(userEdit, 0, 1);

    auto* passLbl = new QLabel("Password:");
    applyLabelStyle(passLbl);
    grid->addWidget(passLbl, 1, 0);
    auto* passEdit = new QLineEdit;
    passEdit->setObjectName("qrzPasswordEdit");
    passEdit->setAccessibleName("QRZ password");
    passEdit->setEchoMode(QLineEdit::Password);
    passEdit->setMaxLength(128);
    grid->addWidget(passEdit, 1, 1);
    // A callsign and a password: fields sized for them, not the page.
    userEdit->setFixedWidth(260);
    passEdit->setFixedWidth(260);
    grid->setColumnStretch(2, 1);
    acctLay->addLayout(grid);

    // Populate the password field from the keychain (async).
    QPointer<QLineEdit> passGuard(passEdit);
    auto passLoaded = std::make_shared<bool>(false);
    svc.readPassword([passGuard, passLoaded](const QString& pw) {
        *passLoaded = true;
        if (passGuard && passGuard->text().isEmpty())
            passGuard->setText(pw);
    });

    connect(userEdit, &QLineEdit::editingFinished, this, [userEdit] {
        QrzLookupSettings::setUsername(userEdit->text().trimmed());
        CallsignLookupService::instance().reloadConfiguration();
    });
    connect(passEdit, &QLineEdit::editingFinished, this, [passEdit, passLoaded] {
        // Don't let a focus-out before the async keychain read completes delete
        // a stored password: skip the save when the field is empty and the read
        // hasn't landed yet (savePassword("") deletes the keychain entry). (#3990)
        if (!*passLoaded && passEdit->text().isEmpty())
            return;
        CallsignLookupService::instance().savePassword(passEdit->text());
    });

    auto* testRow = new QHBoxLayout;
    testRow->setSpacing(8);
    auto* testBtn = new QPushButton("Test Login");
    testBtn->setObjectName("qrzTestLoginBtn");
    testBtn->setAccessibleName("Test QRZ login");
    testRow->addWidget(testBtn);
    auto* testStatus = new QLabel;
    testStatus->setObjectName("qrzTestStatus");
    setTone(testStatus, Tone::Hint);
    testStatus->setWordWrap(true);
    testRow->addWidget(testStatus, 1);
    // Under the fields it tests, not under their captions.
    grid->addLayout(testRow, 2, 1, 1, 2);

    connect(testBtn, &QPushButton::clicked, this,
            [testBtn, testStatus, userEdit, passEdit] {
        const QString user = userEdit->text().trimmed();
        const QString pass = passEdit->text();
        if (user.isEmpty() || pass.isEmpty()) {
            testStatus->setText("Enter a username and password first.");
            return;
        }
        testBtn->setEnabled(false);
        testStatus->setText("Contacting QRZ.com…");
        CallsignLookupService::instance().testLogin(user, pass);
    });
    connect(&svc, &CallsignLookupService::loginTestFinished, this,
            [testBtn, testStatus](bool ok, const QString& message) {
        testBtn->setEnabled(true);
        testStatus->setText(ok
            ? (message.isEmpty() ? QStringLiteral("Login OK.")
                                 : QStringLiteral("Login OK — %1").arg(message))
            : QStringLiteral("Login failed: %1").arg(message));
        setTone(testStatus, ok ? Tone::Ok : Tone::Error);
    });

    root->addWidget(acct);

    // ---- Cache group ----------------------------------------------------
    auto* cache = new QGroupBox("Lookup Cache");
    auto* cacheLay = new QVBoxLayout(cache);
    cacheLay->setSpacing(8);

    auto* cacheDesc = new QLabel(
        "Looked-up callsigns are cached for 7 days so a busy net never asks "
        "QRZ twice for the same station. Station photos are cached alongside.");
    setTone(cacheDesc, Tone::Hint);
    cacheDesc->setWordWrap(true);
    cacheLay->addWidget(cacheDesc);

    auto* cacheRow = new QHBoxLayout;
    cacheRow->setSpacing(8);
    auto* cacheCount = makeValueLabel(QString());
    cacheCount->setObjectName("qrzCacheCount");
    auto refreshCacheCount = [cacheCount] {
        cacheCount->setText(QStringLiteral("%1 cached callsign(s)")
            .arg(CallsignLookupService::instance().cacheEntryCount()));
    };
    refreshCacheCount();
    cacheRow->addWidget(cacheCount);
    cacheRow->addStretch();

    auto* clearBtn = new QPushButton("Clear Cache");
    clearBtn->setObjectName("qrzClearCacheBtn");
    clearBtn->setAccessibleName("Clear QRZ lookup cache");
    connect(clearBtn, &QPushButton::clicked, this, [refreshCacheCount] {
        CallsignLookupService::instance().clearCache();
        refreshCacheCount();
    });
    cacheRow->addWidget(clearBtn);
    cacheLay->addLayout(cacheRow);

    root->addWidget(cache);
    root->addStretch();
    return page;
}

} // namespace AetherSDR
