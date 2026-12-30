#include "RotatorApplet.h"

#include "GreenHeronApplet.h"      // RotorCompass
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
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>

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

} // namespace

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
        m_portSpin->setFixedWidth(52);
        tm.applyStyleSheet(m_portSpin, QStringLiteral("QSpinBox { %1 }").arg(kFieldStyle));
        row->addWidget(m_portSpin);
        outer->addLayout(row);
    }
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    outer->addWidget(m_statusLabel);

    // The heading.
    m_compass = new RotorCompass(this);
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
            tm.applyStyleSheet(b, kButtonStyle);
            row->addWidget(b);
        }
        outer->addLayout(row);
    }

    connect(m_connectBtn, &QPushButton::clicked, this, [this](bool) { toggleConnection(); });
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
    m_hostEdit->setEnabled(!running);
    m_portSpin->setEnabled(!running);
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
        m_compass->setHeading(az, m_hasAsked, m_asked);
        QString r = fmtHeading(az);
        if (m_hasAsked)
            r += QStringLiteral("  \u00B7  asked ") + fmtHeading(m_asked);
        m_readout->setText(r);
    } else {
        m_compass->setHeading(0.0, false, 0.0);
        m_readout->setText(QStringLiteral("--"));
    }
}

} // namespace AetherSDR
