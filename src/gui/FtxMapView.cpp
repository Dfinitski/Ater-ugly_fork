// The FTX map: see FtxMapView.h.
#include "gui/FtxMapView.h"

#include "core/AppSettings.h"
#include "gui/map/MapDisplayWidget.h"

#include <QCheckBox>
#include <QCursor>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// The rows' backgrounds of the FTX window (FtPanel::onDecoded), brighter: a
// dot on the map is small.
QColor kindColor(FtxMapStation::Kind kind)
{
    switch (kind) {
    case FtxMapStation::NewCountry:     return QColor(206, 110, 226);
    case FtxMapStation::NewCountryBand: return QColor(150, 132, 244);
    case FtxMapStation::NewCall:        return QColor(74, 164, 232);
    case FtxMapStation::NewCallBand:    return QColor(64, 196, 196);
    case FtxMapStation::Worked:         return QColor(128, 128, 128);
    case FtxMapStation::ToMe:           return QColor(242, 82, 82);
    case FtxMapStation::Other:          break;
    }
    return QColor(218, 218, 218);
}

bool settingOn(const QString& key, bool def)
{
    const QString v = AppSettings::instance().value(key, def ? QStringLiteral("True") : QStringLiteral("False")).toString();
    return v == QLatin1String("True");
}

QString distText(double km, bool miles)
{
    if (km < 0)
        return QString();
    const long v = std::lround(miles ? km * 0.621371 : km);
    return QStringLiteral("%1 %2").arg(v).arg(miles ? QStringLiteral("mi") : QStringLiteral("km"));
}

}  // namespace

FtxMapView::FtxMapView(QWidget* parent) : QWidget(parent)
{
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(6, 0, 6, 6);
    v->setSpacing(2);

    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(8);
    const QString text = QStringLiteral("color:#c8c8c8;");
    auto* title = new QLabel(QStringLiteral("Map"), this);
    title->setStyleSheet(QStringLiteral("color:#e0e0e0; font-weight:bold;"));
    bar->addWidget(title);
    auto* lastLbl = new QLabel(QStringLiteral("Last"), this);
    lastLbl->setStyleSheet(text);
    bar->addWidget(lastLbl);
    m_minutes = new QSpinBox(this);
    m_minutes->setRange(1, 180);
    m_minutes->setSuffix(QStringLiteral(" min"));
    m_minutes->setValue(std::clamp(AppSettings::instance().value(QStringLiteral("FtxMapMinutes"), 15).toInt(), 1, 180));
    m_minutes->setToolTip(QStringLiteral(
        "The stations heard on this band for these last minutes; an older one fades"));
    bar->addWidget(m_minutes);
    m_paths = new QCheckBox(QStringLiteral("Paths"), this);
    m_paths->setChecked(settingOn(QStringLiteral("FtxMapPaths"), true));
    m_paths->setToolTip(QStringLiteral("The great-circle paths from my locator"));
    bar->addWidget(m_paths);
    m_labels = new QCheckBox(QStringLiteral("Calls"), this);
    m_labels->setChecked(settingOn(QStringLiteral("FtxMapLabels"), true));
    m_labels->setToolTip(QStringLiteral("The callsigns next to the dots"));
    bar->addWidget(m_labels);
    m_terminator = new QCheckBox(QStringLiteral("Day/night"), this);
    m_terminator->setChecked(settingOn(QStringLiteral("FtxMapTerminator"), false));
    m_terminator->setToolTip(QStringLiteral("The day / night line"));
    bar->addWidget(m_terminator);
    m_dark = new QCheckBox(QStringLiteral("Dark"), this);
    m_dark->setChecked(settingOn(QStringLiteral("FtxMapDark"), true));
    m_dark->setToolTip(QStringLiteral("The map darkened"));
    bar->addWidget(m_dark);
    for (QCheckBox* c : {m_paths, m_labels, m_terminator, m_dark})
        c->setStyleSheet(text);
    m_status = new QLabel(this);
    m_status->setStyleSheet(text);
    bar->addWidget(m_status, 1);
    auto* homeBtn = new QPushButton(QStringLiteral("Home"), this);
    homeBtn->setFixedHeight(22);
    homeBtn->setFocusPolicy(Qt::NoFocus);
    homeBtn->setToolTip(QStringLiteral("The map back to my locator"));
    bar->addWidget(homeBtn);
    v->addLayout(bar);

    m_map = new MapDisplayWidget(this);
    m_map->setDetailedAttributionVisible(false);
    m_map->setMinimumHeight(120);
    m_map->setHomeSpanDegrees(90.0);
    m_map->setMarkerDoubleClickEnabled(true);
    m_map->setPathsVisible(m_paths->isChecked());
    m_map->setDayNightTerminatorVisible(m_terminator->isChecked());
    m_map->setBasemapDarkEnabled(m_dark->isChecked());
    v->addWidget(m_map, 1);

    connect(homeBtn, &QPushButton::clicked, m_map, &MapDisplayWidget::resetToHome);
    connect(m_minutes, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        saveSettings();
        refresh();
    });
    connect(m_paths, &QCheckBox::toggled, this, [this](bool on) {
        m_map->setPathsVisible(on);
        saveSettings();
    });
    connect(m_labels, &QCheckBox::toggled, this, [this](bool) {
        saveSettings();
        refresh();
    });
    connect(m_terminator, &QCheckBox::toggled, this, [this](bool on) {
        m_map->setDayNightTerminatorVisible(on);
        saveSettings();
    });
    connect(m_dark, &QCheckBox::toggled, this, [this](bool on) {
        m_map->setBasemapDarkEnabled(on);
        saveSettings();
    });
    connect(m_map, &MapDisplayWidget::markerClicked, this, [](const MapDisplayWidget::Marker& marker) {
        if (!marker.clickInfo.isEmpty())
            QToolTip::showText(QCursor::pos(), marker.clickInfo);
    });
    connect(m_map, &MapDisplayWidget::markerDoubleClicked, this, [this](const MapDisplayWidget::Marker& marker) {
        const QString call = m_callByInfo.value(marker.clickInfo);
        if (!call.isEmpty() && m_haveSource && m_source.call)
            m_source.call(call);
    });

    // The fading (and a station going out of the minutes) between decodes.
    m_fade = new QTimer(this);
    m_fade->setInterval(5000);
    connect(m_fade, &QTimer::timeout, this, [this] {
        if (isVisible())
            refresh();
    });
    m_fade->start();
}

FtxMapView::~FtxMapView() = default;

void FtxMapView::setSource(const Source& source)
{
    m_source = source;
    m_haveSource = static_cast<bool>(source.stations);
    if (source.js8) {
        m_map->setLegend({{QStringLiteral("Heard"), kindColor(FtxMapStation::NewCall)},
                          {QStringLiteral("Calls me"), kindColor(FtxMapStation::ToMe)}});
    } else {
        m_map->setLegend({{QStringLiteral("New country"), kindColor(FtxMapStation::NewCountry)},
                          {QStringLiteral("New country on band"), kindColor(FtxMapStation::NewCountryBand)},
                          {QStringLiteral("New call"), kindColor(FtxMapStation::NewCall)},
                          {QStringLiteral("New call on band"), kindColor(FtxMapStation::NewCallBand)},
                          {QStringLiteral("Worked"), kindColor(FtxMapStation::Worked)},
                          {QStringLiteral("Calls me"), kindColor(FtxMapStation::ToMe)},
                          {QStringLiteral("Other"), kindColor(FtxMapStation::Other)}});
    }
    refresh();
}

void FtxMapView::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    refresh();
}

void FtxMapView::saveSettings()
{
    auto& as = AppSettings::instance();
    as.setValue(QStringLiteral("FtxMapMinutes"), m_minutes->value());
    as.setValue(QStringLiteral("FtxMapPaths"), m_paths->isChecked() ? QStringLiteral("True") : QStringLiteral("False"));
    as.setValue(QStringLiteral("FtxMapLabels"), m_labels->isChecked() ? QStringLiteral("True") : QStringLiteral("False"));
    as.setValue(QStringLiteral("FtxMapTerminator"), m_terminator->isChecked() ? QStringLiteral("True") : QStringLiteral("False"));
    as.setValue(QStringLiteral("FtxMapDark"), m_dark->isChecked() ? QStringLiteral("True") : QStringLiteral("False"));
    as.save();
}

void FtxMapView::refresh()
{
    if (!m_haveSource) {
        m_map->clearMarkers();
        m_status->clear();
        return;
    }
    // My place: the locator of the window (moved when it is edited).
    double hl = 0.0;
    double ho = 0.0;
    QString hlabel;
    if (m_source.home && m_source.home(hl, ho, hlabel)) {
        const bool moved = !m_homeSet || std::abs(hl - m_homeLat) > 1e-6
                           || std::abs(ho - m_homeLon) > 1e-6 || hlabel != m_homeLabel;
        if (moved) {
            const bool first = !m_homeSet;
            m_homeSet = true;
            m_homeLat = hl;
            m_homeLon = ho;
            m_homeLabel = hlabel;
            m_map->setHomePosition(hl, ho, hlabel);
            if (first)
                m_map->resetToHome();
        }
    }

    const int maxAge = m_minutes->value() * 60;
    const QVector<FtxMapStation> list = m_source.stations(maxAge);
    const bool miles = m_source.miles && m_source.miles();
    const bool labels = m_labels->isChecked();
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QVector<MapDisplayWidget::Marker> markers;
    markers.reserve(list.size());
    m_callByInfo.clear();
    double farKm = -1.0;
    QString farCall;
    for (const FtxMapStation& s : list) {
        MapDisplayWidget::Marker m;
        m.lat = s.lat;
        m.lon = s.lon;
        m.label = labels ? s.call : QString();
        // Fading: full colour when just heard, a third of it at the end of
        // the minutes.
        const double age = std::clamp(static_cast<double>(s.last.secsTo(now)) / std::max(1, maxAge), 0.0, 1.0);
        QColor c = kindColor(s.kind);
        c.setAlpha(static_cast<int>(std::lround(255.0 - 170.0 * age)));
        m.color = c;
        m.pathEnabled = m_homeSet;
        QString card = QStringLiteral("<div style='white-space:nowrap;'><b>%1</b>").arg(s.call.toHtmlEscaped());
        if (!s.grid.isEmpty())
            card += QStringLiteral(" %1").arg(s.grid.toHtmlEscaped());
        if (!s.country.isEmpty())
            card += QStringLiteral("<br>%1").arg(s.country.toHtmlEscaped());
        QStringList facts;
        const QString d = distText(s.km, miles);
        if (!d.isEmpty())
            facts << d;
        if (s.az >= 0)
            facts << QStringLiteral("%1").arg(std::lround(s.az)) + QChar(0x00B0);
        facts << QStringLiteral("%1 dB").arg(s.snr);
        card += QStringLiteral("<br>") + facts.join(QStringLiteral(" · "));
        card += QStringLiteral("<br>%1 UTC · %2 Hz").arg(s.last.toString(QStringLiteral("HH:mm:ss"))).arg(s.freq);
        if (!s.message.isEmpty())
            card += QStringLiteral("<br><tt>%1</tt>").arg(s.message.toHtmlEscaped());
        if (!s.exact)
            card += QStringLiteral("<br><i>no locator heard: the centre of its country</i>");
        card += QStringLiteral("<br><i>double click: call it</i></div>");
        m.tooltip = card;
        m.clickInfo = card;
        m_callByInfo.insert(card, s.call);
        markers.append(m);
        if (s.km > farKm) {
            farKm = s.km;
            farCall = s.call;
        }
    }
    m_map->setMarkers(markers);
    QString st = QStringLiteral("%1 station%2").arg(list.size()).arg(list.size() == 1 ? QString() : QStringLiteral("s"));
    if (farKm >= 0)
        st += QStringLiteral(" · farthest %1, %2").arg(farCall, distText(farKm, miles));
    if (!m_homeSet)
        st += QStringLiteral(" · no locator of mine: no distances");
    m_status->setText(st);
}

}  // namespace AetherSDR
