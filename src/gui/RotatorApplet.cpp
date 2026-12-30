#include "RotatorApplet.h"

#include "core/AppSettings.h"
#include "core/RotatorClient.h"
#include "core/ThemeManager.h"

#include <QComboBox>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <QtMath>

#include <cmath>
#include <functional>

namespace AetherSDR {

namespace {

// The GHE tile's styles (GreenHeronApplet.cpp), so the two look alike.
const QString kButtonStyle = QStringLiteral(
    "QPushButton { background: {{color.toggle.background}}; "
    "border: 1px solid {{color.toggle.border}}; border-radius: 3px; "
    "padding: 2px 2px; font-size: 10px; font-weight: bold; "
    "color: {{color.toggle.foreground}}; text-align: center; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:disabled { color: {{color.toggle.foreground.disabled}}; "
    "background: {{color.toggle.background.disabled}}; "
    "border: 1px solid {{color.toggle.border.disabled}}; }"
    "QPushButton:checked { "
    "background-color: {{color.toggle.success.background.checked}}; "
    "color: {{color.toggle.success.foreground.checked}}; "
    "border: 1px solid {{color.toggle.success.border.checked}}; }");

// Build 1221 (operator, 30.12: "the Turn Stop Park buttons larger, in
// proportion" -- to the heading field's 16 px).
const QString kBigButtonStyle = QStringLiteral(
    "QPushButton { background: {{color.toggle.background}}; "
    "border: 1px solid {{color.toggle.border}}; border-radius: 3px; "
    "padding: 4px 6px; font-size: 14px; font-weight: bold; "
    "color: {{color.toggle.foreground}}; text-align: center; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:disabled { color: {{color.toggle.foreground.disabled}}; "
    "background: {{color.toggle.background.disabled}}; "
    "border: 1px solid {{color.toggle.border.disabled}}; }");

const QString kLabelStyle = QStringLiteral(
    "color: {{color.text.label}}; font-size: 10px; font-weight: bold;");

const QString kFieldStyle =
    QStringLiteral("background: {{color.background.1}}; "
                   "border: 1px solid {{color.background.1}}; border-radius: 3px; "
                   "padding: 2px 4px; color: {{color.text.primary}}; font-size: 10px;");

QString statusStyle(const QString& colourToken)
{
    return QStringLiteral("color: {{%1}}; font-size: 10px;").arg(colourToken);
}

const QString kKeyLink = QStringLiteral("RotatorLink");          // 0 PSTRotator, 1 rotctld
const QString kKeyHost = QStringLiteral("RotatorHost");
const QString kKeyPort = QStringLiteral("RotatorPort");
const QString kKeyConnected = QStringLiteral("RotatorConnected"); // reconnect at start

// Build 1220 (operator, 30.12: "the degrees field narrower, a larger font, and
// its arrows are invisible now"): a style sheet on a spin box drops the native
// arrows, so they are drawn -- two small triangles in PNGs in the temp folder,
// as the FTX window's spin boxes do (MainWindow_Ftx.cpp).
QString headingSpinStyle()
{
    auto arrow = [](const QString& name, bool up) -> QString {
        const QString path = QDir(QDir::tempPath())
                                 .filePath(QStringLiteral("aethersdr-rot-%1.png").arg(name));
        QImage img(16, 10, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(200, 216, 232));
            const QPointF upTri[] = {{2, 9}, {14, 9}, {8, 1}};
            const QPointF downTri[] = {{2, 1}, {14, 1}, {8, 9}};
            p.drawPolygon(up ? upTri : downTri, 3);
        }
        return img.save(path, "PNG") ? QString(path).replace(QLatin1Char('\\'), QLatin1Char('/'))
                                     : QString();
    };
    const QString up = arrow(QStringLiteral("up"), true);
    const QString down = arrow(QStringLiteral("down"), false);
    QString css = QStringLiteral(
        "QSpinBox { background: {{color.background.1}}; "
        "border: 1px solid {{color.background.1}}; border-radius: 3px; "
        "padding: 1px 18px 1px 4px; color: {{color.text.primary}}; "
        "font-size: 16px; font-weight: bold; }"
        "QSpinBox::up-button, QSpinBox::down-button {"
        " subcontrol-origin: border; width: 16px; border: none;"
        " border-left: 1px solid {{color.border.strong}}; background: transparent; }"
        "QSpinBox::up-button { subcontrol-position: top right; }"
        "QSpinBox::down-button { subcontrol-position: bottom right; }"
        "QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: {{color.background.2}}; }");
    if (!up.isEmpty() && !down.isEmpty()) {
        css += QStringLiteral(
            "QSpinBox::up-arrow { image: url(\"%1\"); width: 8px; height: 5px; }"
            "QSpinBox::down-arrow { image: url(\"%2\"); width: 8px; height: 5px; }")
                   .arg(up, down);
    }
    return css;
}

QString fmtHeading(double az)
{
    return QString::number(az, 'f', 1) + QChar(0x00B0);
}

// Heading 0 is north, growing clockwise; screen y grows downward.
QPointF headingPoint(const QPointF& centre, double radius, double headingDeg)
{
    const double rad = qDegreesToRadians(headingDeg);
    return {centre.x() + radius * std::sin(rad), centre.y() - radius * std::cos(rad)};
}

QPainterPath needlePath(const QPointF& centre, double length, double width, double heading)
{
    QPainterPath n;
    n.moveTo(headingPoint(centre, length, heading));
    n.lineTo(headingPoint(centre, width, heading - 90.0));
    n.lineTo(headingPoint(centre, width, heading + 90.0));
    n.closeSubpath();
    return n;
}

const QColor kOrange(255, 140, 0);

} // namespace

// ANAN fork build 1221 (operator, 30.12: "on the circle an orange needle the
// user sets by a click, and that sets the degrees at once; as it turns, the
// white needle goes toward the orange one"). The GHE tile's dial (RotorCompass)
// is read-only by design and stays so; this one is the ROT applet's own.
class RotatorDial : public QWidget {
public:
    explicit RotatorDial(QWidget* parent = nullptr) : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::CrossCursor);
        setToolTip(QStringLiteral("Click a heading: the orange needle goes there and the antenna turns to it.\n"
                                  "The white needle is the heading the rotator reports."));
    }

    std::function<void(double)> onPick;

    void setHeading(bool hasReported, double reported, bool hasAsked, double asked)
    {
        if (hasReported == m_hasReported && hasAsked == m_hasAsked
            && std::abs(reported - m_reported) < 1e-6 && std::abs(asked - m_asked) < 1e-6)
            return;
        m_hasReported = hasReported;
        m_reported = reported;
        m_hasAsked = hasAsked;
        m_asked = asked;
        update();
    }

    QSize sizeHint() const override { return {190, 190}; }
    QSize minimumSizeHint() const override { return {120, 120}; }

protected:
    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ev->button() != Qt::LeftButton || !onPick) {
            QWidget::mousePressEvent(ev);
            return;
        }
        const QPointF c = QRectF(rect()).center();
        const QPointF d = ev->position() - c;
        if (std::hypot(d.x(), d.y()) < 6.0)
            return;   // the hub: no direction
        double deg = qRadiansToDegrees(std::atan2(d.x(), -d.y()));
        if (deg < 0.0)
            deg += 360.0;
        deg = std::fmod(std::round(deg), 360.0);
        onPick(deg);
        ev->accept();
    }

    void paintEvent(QPaintEvent*) override
    {
        auto& theme = ThemeManager::instance();
        const QColor ring = theme.color(this, QStringLiteral("color.text.disabled"));
        const QColor label = theme.color(this, QStringLiteral("color.text.label"));
        const QColor white = theme.color(this, QStringLiteral("color.text.primary"));
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF box = rect();
        const double side = std::min(box.width(), box.height());
        const QPointF centre = box.center();
        const double radius = side / 2.0 - 14.0;
        if (radius <= 4.0)
            return;
        p.setPen(QPen(ring, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(centre, radius, radius);
        QFont f = font();
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.0));
        p.setFont(f);
        const QFontMetricsF fm(f);
        for (int deg = 0; deg < 360; deg += 30) {
            const bool cardinal = (deg % 90) == 0;
            p.setPen(QPen(cardinal ? label : ring, cardinal ? 1.4 : 1.0));
            p.drawLine(headingPoint(centre, radius - (cardinal ? 8.0 : 4.0), deg),
                       headingPoint(centre, radius, deg));
            if (!cardinal)
                continue;
            const QString letter = deg == 0 ? QStringLiteral("N") : deg == 90 ? QStringLiteral("E")
                                 : deg == 180 ? QStringLiteral("S") : QStringLiteral("W");
            const QPointF at = headingPoint(centre, radius + 8.0, deg);
            p.setPen(label);
            p.drawText(QRectF(at.x() - fm.horizontalAdvance(letter) / 2.0, at.y() - fm.height() / 2.0,
                              fm.horizontalAdvance(letter), fm.height()),
                       Qt::AlignCenter, letter);
        }
        p.setPen(Qt::NoPen);
        // The asked heading: orange, under the white one.
        if (m_hasAsked) {
            p.setBrush(kOrange);
            p.drawPath(needlePath(centre, radius - 2.0, 4.0, m_asked));
        }
        // The reported heading: white, on top.
        if (m_hasReported) {
            p.setBrush(white);
            p.drawPath(needlePath(centre, radius - 8.0, 5.0, m_reported));
        }
        p.setBrush(m_hasReported ? white : ring);
        p.drawEllipse(centre, 2.5, 2.5);
    }

private:
    bool   m_hasReported{false};
    double m_reported{0.0};
    bool   m_hasAsked{false};
    double m_asked{0.0};
};

RotatorApplet::RotatorApplet(QWidget* parent) : QWidget(parent)
{
    m_client = new RotatorClient(this);
    buildUI();
    auto& s = AppSettings::instance();
    const int link = s.value(kKeyLink, 0).toInt() == 1 ? 1 : 0;
    {
        QSignalBlocker b(m_linkCombo);
        m_linkCombo->setCurrentIndex(link);
    }
    m_hostEdit->setText(s.value(kKeyHost, QStringLiteral("127.0.0.1")).toString());
    const int defPort = link == 1 ? static_cast<int>(RotatorClient::kRotctldDefaultPort)
                                  : static_cast<int>(RotatorClient::kPstDefaultPort);
    m_portSpin->setValue(s.value(kKeyPort, defPort).toInt());
    connect(m_client, &RotatorClient::stateChanged, this, &RotatorApplet::syncState);
    connect(m_client, &RotatorClient::headingChanged, this, [this](double) { syncState(); });
    syncState();
}

void RotatorApplet::buildUI()
{
    auto& tm = ThemeManager::instance();
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 4);
    outer->setSpacing(4);

    // The link.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_linkCombo = new QComboBox(this);
        m_linkCombo->addItem(QStringLiteral("PSTRotator"));
        m_linkCombo->addItem(QStringLiteral("Hamlib rotctld"));
        m_linkCombo->setToolTip(QStringLiteral(
            "PSTRotator: its UDP Control (Setup > UDP Control in PSTRotator), port 12000;\n"
            "the heading comes back on the next port (12001).\n"
            "Hamlib rotctld: a rotctld server (TCP), port 4533."));
        tm.applyStyleSheet(m_linkCombo, QStringLiteral("QComboBox { %1 }").arg(kFieldStyle));
        row->addWidget(m_linkCombo, 1);
        m_connectBtn = new QPushButton(QStringLiteral("Connect"), this);
        m_connectBtn->setCheckable(true);
        m_connectBtn->setFixedWidth(72);
        tm.applyStyleSheet(m_connectBtn, kButtonStyle);
        row->addWidget(m_connectBtn);
        outer->addLayout(row);
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        auto* hostLabel = new QLabel(QStringLiteral("Host"), this);
        tm.applyStyleSheet(hostLabel, kLabelStyle);
        row->addWidget(hostLabel);
        m_hostEdit = new QLineEdit(this);
        m_hostEdit->setPlaceholderText(QStringLiteral("127.0.0.1"));
        m_hostEdit->setToolTip(QStringLiteral("The computer PSTRotator or rotctld runs on."));
        tm.applyStyleSheet(m_hostEdit, QStringLiteral("QLineEdit { %1 }").arg(kFieldStyle));
        row->addWidget(m_hostEdit, 1);
        auto* portLabel = new QLabel(QStringLiteral("Port"), this);
        tm.applyStyleSheet(portLabel, kLabelStyle);
        row->addWidget(portLabel);
        m_portSpin = new QSpinBox(this);
        m_portSpin->setRange(1, 65534);
        m_portSpin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        m_portSpin->setFixedWidth(60);   // build 1222: five digits
        tm.applyStyleSheet(m_portSpin, QStringLiteral("QSpinBox { %1 }").arg(kFieldStyle));
        row->addWidget(m_portSpin);
        outer->addLayout(row);
    }
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    outer->addWidget(m_statusLabel);

    // The heading.
    m_compass = new RotatorDial(this);
    m_compass->onPick = [this](double az) { turnFromDial(az); };
    outer->addWidget(m_compass);
    m_readout = new QLabel(this);
    m_readout->setAlignment(Qt::AlignCenter);
    tm.applyStyleSheet(m_readout, statusStyle(QStringLiteral("color.text.primary")));
    outer->addWidget(m_readout);

    // Turning.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_headingSpin = new QSpinBox(this);
        m_headingSpin->setRange(0, 359);
        m_headingSpin->setWrapping(true);
        m_headingSpin->setSuffix(QString(QChar(0x00B0)));
        m_headingSpin->setToolTip(QStringLiteral(
            "The heading to turn to. Nothing is sent until Turn (or Enter)."));
        // Build 1220: narrow, a large font, arrows of its own (headingSpinStyle).
        m_headingSpin->setFixedWidth(78);
        tm.applyStyleSheet(m_headingSpin, headingSpinStyle());
        row->addWidget(m_headingSpin);
        m_turnBtn = new QPushButton(QStringLiteral("Turn"), this);
        m_turnBtn->setToolTip(QStringLiteral("Turn the antenna to the heading on the left."));
        m_stopBtn = new QPushButton(QStringLiteral("Stop"), this);
        m_stopBtn->setToolTip(QStringLiteral("Stop the rotator."));
        m_parkBtn = new QPushButton(QStringLiteral("Park"), this);
        m_parkBtn->setToolTip(QStringLiteral("Park the antenna (the park heading set in PSTRotator / the rotator)."));
        for (QPushButton* b : {m_turnBtn, m_stopBtn, m_parkBtn}) {
            b->setAutoDefault(false);
            tm.applyStyleSheet(b, kBigButtonStyle);   // build 1221
            row->addWidget(b);
        }
        outer->addLayout(row);
    }

    connect(m_connectBtn, &QPushButton::clicked, this, [this](bool) { toggleConnection(); });
    // Build 1222: a new host or port -- kept, and the link made anew with it.
    connect(m_hostEdit, &QLineEdit::editingFinished, this, [this] { applyHostPort(); });
    connect(m_portSpin, &QAbstractSpinBox::editingFinished, this, [this] { applyHostPort(); });
    connect(m_linkCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &RotatorApplet::onLinkChanged);
    connect(m_turnBtn, &QPushButton::clicked, this, [this] { sendTurn(); });
    connect(m_headingSpin, &QAbstractSpinBox::editingFinished, this, [this] {
        // Enter in the field turns; leaving it by Tab or a click does not.
        if (m_headingSpin->hasFocus())
            sendTurn();
    });
    connect(m_stopBtn, &QPushButton::clicked, this, [this] { m_client->stopRotator(); });
    connect(m_parkBtn, &QPushButton::clicked, this, [this] {
        if (m_client->park())
            m_hasAsked = false;
        syncState();
    });
}

void RotatorApplet::setFeatureEnabled(bool on)
{
    if (on == m_featureOn)
        return;
    m_featureOn = on;
    if (!on) {
        m_client->stopLink();
    } else if (AppSettings::instance().value(kKeyConnected, QStringLiteral("False")).toString()
               == QStringLiteral("True")) {
        // Connected when the program closed: again.
        toggleConnection();
    }
    syncState();
}

void RotatorApplet::onLinkChanged(int index)
{
    // The other link's usual port, unless the operator set another one.
    const int p = m_portSpin->value();
    if (index == 1 && p == RotatorClient::kPstDefaultPort)
        m_portSpin->setValue(RotatorClient::kRotctldDefaultPort);
    else if (index == 0 && p == RotatorClient::kRotctldDefaultPort)
        m_portSpin->setValue(RotatorClient::kPstDefaultPort);
    if (m_client->running()) {
        m_client->stopLink();
        toggleConnection();
    }
    saveSettings();
}

void RotatorApplet::toggleConnection()
{
    auto& s = AppSettings::instance();
    if (m_client->running()) {
        m_client->stopLink();
        s.setValue(kKeyConnected, QStringLiteral("False"));
    } else if (m_featureOn) {
        const auto link = m_linkCombo->currentIndex() == 1 ? RotatorClient::Link::Rotctld
                                                           : RotatorClient::Link::PstRotator;
        m_client->start(link, m_hostEdit->text(), static_cast<quint16>(m_portSpin->value()));
        s.setValue(kKeyConnected, QStringLiteral("True"));
    }
    saveSettings();
    syncState();
}

void RotatorApplet::applyHostPort()
{
    auto& s = AppSettings::instance();
    const QString host = m_hostEdit->text().trimmed();
    const int port = m_portSpin->value();
    const bool changed = host != s.value(kKeyHost).toString() || port != s.value(kKeyPort).toInt();
    saveSettings();
    if (changed && m_client->running()) {
        m_client->stopLink();
        toggleConnection();
    }
}

void RotatorApplet::saveSettings()
{
    auto& s = AppSettings::instance();
    s.setValue(kKeyLink, m_linkCombo->currentIndex());
    s.setValue(kKeyHost, m_hostEdit->text().trimmed());
    s.setValue(kKeyPort, m_portSpin->value());
    s.save();
}

void RotatorApplet::sendTurn()
{
    const double az = m_headingSpin->value();
    if (m_client->turnTo(az)) {
        m_hasAsked = true;
        m_asked = az;
    }
    syncState();
}

// Build 1221: a click on the dial -- the field takes the degrees, the turn goes.
void RotatorApplet::turnFromDial(double azimuth)
{
    if (!m_client->running() || !m_client->online())
        return;
    {
        QSignalBlocker b(m_headingSpin);
        m_headingSpin->setValue(static_cast<int>(std::lround(azimuth)) % 360);
    }
    sendTurn();
}

void RotatorApplet::syncState()
{
    auto& tm = ThemeManager::instance();
    const bool running = m_client->running();
    {
        QSignalBlocker b(m_connectBtn);
        m_connectBtn->setChecked(running);
        m_connectBtn->setText(running ? QStringLiteral("Disconnect") : QStringLiteral("Connect"));
    }
    m_connectBtn->setEnabled(m_featureOn);
    m_linkCombo->setEnabled(true);
    // Build 1222 (operator, 30.12: "I cannot enter the port, why?"): the host
    // and the port were locked while connected (also while only waiting for
    // PSTRotator). Now always editable; a change applies on Enter / leaving
    // the field (applyHostPort()).
    m_hostEdit->setEnabled(true);
    m_portSpin->setEnabled(true);
    const bool can = running && m_client->online();
    m_turnBtn->setEnabled(can);
    m_stopBtn->setEnabled(can);
    m_parkBtn->setEnabled(can);

    QString text, token;
    if (!running) {
        text = QStringLiteral("Not connected");
        token = QStringLiteral("color.text.disabled");
    } else if (m_client->online()) {
        text = m_client->link() == RotatorClient::Link::PstRotator
            ? QStringLiteral("PSTRotator: connected") : QStringLiteral("rotctld: connected");
        token = QStringLiteral("color.accent.success");
    } else if (!m_client->lastError().isEmpty()) {
        text = m_client->lastError();
        token = QStringLiteral("color.accent.warning");
    } else {
        text = m_client->link() == RotatorClient::Link::PstRotator
            ? QStringLiteral("Waiting for PSTRotator (UDP Control on?)")
            : QStringLiteral("Connecting to rotctld...");
        token = QStringLiteral("color.text.disabled");
    }
    m_statusLabel->setText(text);
    tm.applyStyleSheet(m_statusLabel, statusStyle(token));

    if (running && m_client->hasHeading()) {
        const double az = m_client->heading();
        m_compass->setHeading(true, az, m_hasAsked, m_asked);
        QString r = fmtHeading(az);
        if (m_hasAsked)
            r += QStringLiteral("  \u00B7  asked ") + fmtHeading(m_asked);
        m_readout->setText(r);
    } else {
        m_compass->setHeading(false, 0.0, false, 0.0);
        m_readout->setText(QStringLiteral("--"));
    }
}

} // namespace AetherSDR
