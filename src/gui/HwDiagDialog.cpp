#include "gui/HwDiagDialog.h"

#include "core/backends/anan/P2Transport.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "models/RadioModel.h"

#include <QDateTime>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLayout>
#include <QTextDocument>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

// Build 1080: two rows of 16 small LEDs, D15..D0 in groups of 8, for ADC1
// and ADC2: green = the line toggled (bit 1), red = it did not (bit 0),
// grey = no data.
class AdcLineLeds : public QWidget {
public:
    explicit AdcLineLeds(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFixedSize(kLeft + 16 * kStep + kGroupGap + 4, 2 * kRowH + 2);
    }
    void setMasks(bool have, quint16 adc1, quint16 adc2)
    {
        if (have == m_have && adc1 == m_mask[0] && adc2 == m_mask[1])
            return;
        m_have = have;
        m_mask[0] = adc1;
        m_mask[1] = adc2;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QFont small = font();
        small.setPixelSize(9);
        QFont name = font();
        name.setPixelSize(11);
        name.setBold(true);
        const QColor text = palette().color(QPalette::WindowText);
        for (int adc = 0; adc < 2; ++adc) {
            const int y0 = adc * kRowH;
            p.setFont(name);
            p.setPen(text);
            p.drawText(QRect(0, y0 + 10, kLeft - 6, kLed + 4), Qt::AlignLeft | Qt::AlignVCenter,
                       QStringLiteral("ADC%1").arg(adc + 1));
            for (int i = 0; i < 16; ++i) {
                const int bit = 15 - i;
                const int x = kLeft + i * kStep + (i >= 8 ? kGroupGap : 0);
                p.setFont(small);
                p.setPen(text);
                p.drawText(QRect(x - 3, y0, kStep, 10), Qt::AlignHCenter | Qt::AlignTop,
                           QString::number(bit));
                const QColor fill = !m_have ? QColor(0x55, 0x55, 0x55)
                    : ((m_mask[std::size_t(adc)] >> bit) & 1u) ? QColor(0x30, 0xe0, 0x30)
                                                                 : QColor(0xff, 0x50, 0x50);
                p.setPen(QPen(fill.darker(160), 1));
                p.setBrush(fill);
                p.drawEllipse(QRect(x + (kStep - 6 - kLed) / 2, y0 + 12, kLed, kLed));
            }
        }
    }

private:
    static constexpr int kLeft = 40;      // "ADC1" column
    static constexpr int kStep = 18;      // one LED column
    static constexpr int kGroupGap = 12;  // between D15..D8 and D7..D0
    static constexpr int kLed = 10;
    static constexpr int kRowH = 30;
    bool m_have = false;
    std::array<quint16, 2> m_mask{};
};

namespace {
long long msNow() { return QDateTime::currentMSecsSinceEpoch(); }
const QString kRed = QStringLiteral("#ff6060");
const QString kGreen = QStringLiteral("#30e030");
const QString kAmber = QStringLiteral("#e0b020");

// Counter -> (status byte, width in bytes, first layout version).
struct CounterDef {
    int at;
    int width;
    int since;
};
constexpr CounterDef kDefs[] = {
    {16, 2, 3}, {18, 2, 3}, {20, 2, 3}, {24, 2, 3}, {26, 2, 3},   // link
    {8, 2, 6}, {10, 2, 6},                                         // PHY
    {34, 2, 1}, {36, 2, 1}, {40, 2, 1}, {42, 2, 1}, {44, 2, 1},    // buffers
    {51, 1, 2}, {52, 1, 2},                                        // codec
};

// Build 1086 / 1087 (operator, 16.12: the rest of a line must not jump while
// a number changes -- in the normal font, with room kept for the number):
// `text` right-aligned in `width` digit places, padded with FIGURE SPACE
// (U+2007), which is exactly as wide as a digit.
QString digitField(const QString& text, int width)
{
    QString padded = text;
    while (padded.size() < width)
        padded.prepend(QChar(0x2007));
    return padded;
}

QString cnt(unsigned long long v)
{
    return v ? QStringLiteral("<span style='color:%1'><b>%2</b></span>").arg(kRed).arg(v)
             : QStringLiteral("<b>0</b>");
}

QGroupBox* group(const QString& title, QLabel*& label)
{
    auto* g = new QGroupBox(title);
    auto* l = new QVBoxLayout(g);
    label = new QLabel;
    label->setTextFormat(Qt::RichText);
    label->setWordWrap(true);
    label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->addWidget(label);
    return g;
}
}  // namespace

HwDiagDialog::HwDiagDialog(RadioModel* model, QWidget* parent)
    : PersistentDialog(tr("HW Diag"), QStringLiteral("HwDiagGeometry"), parent)
    , m_model(model)
{
    auto* top = new QVBoxLayout(bodyWidget());
    top->setSpacing(6);
    m_head = new QLabel;
    m_head->setTextFormat(Qt::RichText);
    m_head->setWordWrap(true);
    top->addWidget(m_head);
    top->addWidget(group(tr("Ethernet: radio receive (PC → radio)"), m_eth));
    top->addWidget(group(tr("PHY KSZ9031"), m_phy));
    top->addWidget(group(tr("Radio buffers (since the program started the radio)"), m_buf));
    top->addWidget(group(tr("Codec (since radio power-on)"), m_codec));
    top->addWidget(group(tr("10 MHz Reference"), m_ref));
    // Build 1080 (operator, 16.12): Odyssey-3 only. Build 1083 (operator,
    // 16.12: "too low -- the same gap to the group above as the others"):
    // right under the 10 MHz Reference group, not below the log.
    m_adcBox = new QGroupBox(tr("ADC data lines (Odyssey-3, firmware 2.2 ANP or later)"));
    auto* adcLayout = new QVBoxLayout(m_adcBox);
    m_adcHead = new QLabel;
    m_adcHead->setTextFormat(Qt::RichText);
    m_adcHead->setWordWrap(true);
    adcLayout->addWidget(m_adcHead);
    m_adcLeds = new AdcLineLeds;
    m_adcLeds->setToolTip(tr("Activity of the ADC data lines D15..D0 over the last 100 ms:\n"
                             "green = the line changed (1), red = it did not (0), grey = no data."));
    adcLayout->addWidget(m_adcLeds, 0, Qt::AlignLeft);
    m_adcBox->setVisible(false);
    top->addWidget(m_adcBox);

    auto* row = new QHBoxLayout;
    m_reset = new QPushButton(tr("Reset counters"));
    m_count = new QPushButton(tr("Count 4000 packets"));
    m_count->setToolTip(tr("Errors over ~4000 I/Q packets at the current power: compare drive 0 with normal power.\n"
                           "Almost no errors without RF means transmitter pickup."));
    row->addWidget(m_reset);
    row->addWidget(m_count);
    row->addStretch(1);
    top->addLayout(row);
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    // Build 1093 (operator, 17.12: "the window is taller than needed -- let
    // its height follow the content"): the log keeps six lines, and the
    // window's height is the content's (fitHeightToContent).
    {
        const int frame = 2 * m_log->frameWidth()
            + int(std::ceil(2 * m_log->document()->documentMargin()));
        m_log->setFixedHeight(QFontMetrics(m_log->font()).lineSpacing() * 6 + frame);
    }
    // Build 1094 (operator, 17.12: "the window is that tall because of a
    // useless empty element at the bottom -- remove it"): the log is shown
    // only once it has something to say (the "Count 4000 packets" results).
    m_log->setVisible(false);
    top->addWidget(m_log);

    connect(m_reset, &QPushButton::clicked, this, &HwDiagDialog::resetCounters);
    connect(m_count, &QPushButton::clicked, this, [this] {
        auto* be = m_model ? dynamic_cast<hl2::Hl2Backend*>(m_model->backend()) : nullptr;
        auto* t = be ? qobject_cast<anan::P2Transport*>(be->ananTransport()) : nullptr;
        const auto s = t ? t->statusSnapshot() : anan::P2Transport::StatusSnapshot{};
        if (!s.valid || !s.mox || s.b[47] < 3) {
            logLine(tr("Count: needs a transmission (I/Q packets flowing) and status layout 3 or later."));
            return;
        }
        m_counting = true;
        m_countBase = m_total;
        m_countBaseDuc = s.ducPacketsSent;
        m_countDrive = s.drive;
        m_count->setEnabled(false);
        logLine(tr("Count: started, drive %1 of 255 ...").arg(s.drive));
    });

    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &HwDiagDialog::tick);
    // Build 1093: lines come and go (ADC group, wrapped text) -- keep the
    // height on the content.
    connect(m_timer, &QTimer::timeout, this, &HwDiagDialog::fitHeightToContent);
    m_timer->start();
    tick();
}

void HwDiagDialog::showEvent(QShowEvent* event)
{
    PersistentDialog::showEvent(event);   // restores the saved geometry first
    QTimer::singleShot(0, this, &HwDiagDialog::fitHeightToContent);
}

// Build 1093: the window's height is what its content needs at the current
// width (the width stays the operator's).
void HwDiagDialog::fitHeightToContent()
{
    if (!isVisible() || isMaximized() || isFullScreen() || !layout())
        return;
    layout()->activate();
    const int target = std::max(minimumSizeHint().height(),
                                hasHeightForWidth() ? heightForWidth(width()) : sizeHint().height());
    if (target > 0 && target != height())
        resize(width(), target);
}

void HwDiagDialog::logLine(const QString& t)
{
    m_log->appendPlainText(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss ")) + t);
    if (m_log->isHidden()) {   // build 1094: shown with its first line
        m_log->setVisible(true);
        QTimer::singleShot(0, this, &HwDiagDialog::fitHeightToContent);
    }
}

void HwDiagDialog::resetCounters()
{
    m_zero = m_total;
    m_zeroDuc = m_ducNow;
    m_fcsHist.clear();
    tick();
}

void HwDiagDialog::tick()
{
    auto* be = m_model ? dynamic_cast<hl2::Hl2Backend*>(m_model->backend()) : nullptr;
    auto* t = be ? qobject_cast<anan::P2Transport*>(be->ananTransport()) : nullptr;
    // Build 1080: the ADC line LEDs, for an Odyssey-3 only.
    const bool odyssey3 = m_model && m_model->backendCapabilities().model == QLatin1String("Odyssey-3");
    if (m_adcBox->isVisible() != odyssey3)
        m_adcBox->setVisible(odyssey3);
    if (odyssey3) {
        const auto a = t ? t->adcLinesSnapshot() : anan::P2Transport::AdcLinesSnapshot{};
        const bool fresh = a.valid && a.ageMs >= 0 && a.ageMs < 1000;
        m_adcLeds->setMasks(fresh, a.mask[0], a.mask[1]);
        if (!t)
            m_adcHead->setText(tr("No data (radio not connected)."));
        else if (!a.valid)
            m_adcHead->setText(tr("<span style='color:%1'>No data</span> -- no ADC diagnostics packet "
                                  "(port 1050) from the radio: firmware before 2.2 ANP, or the radio "
                                  "is not running.").arg(kAmber));
        else if (!fresh)
            m_adcHead->setText(tr("<span style='color:%1'>No data</span> -- the last packet came %2 s ago.")
                                   .arg(kAmber).arg(a.ageMs / 1000));
        // Build 1086 (operator, 16.12): no counters line -- the line is
        // shown only to say "No data".
        if (m_adcHead->isHidden() != fresh)
            m_adcHead->setHidden(fresh);
    }
    if (!t) {
        m_head->setText(tr("<b>Radio not connected.</b>"));
        for (QLabel* l : {m_eth, m_phy, m_buf, m_codec, m_ref})
            l->setText(QStringLiteral("--"));
        m_have = false;
        return;
    }
    const auto s = t->statusSnapshot();
    const long long now = msNow();
    const auto& b = s.b;
    const int layout = s.valid ? int(b[47]) : 0;
    auto be16 = [&](int i) { return unsigned((unsigned(b[std::size_t(i)]) << 8) | b[std::size_t(i + 1)]); };

    // The first status: take the baseline.
    if (s.valid && !m_have) {
        for (int k = 0; k < kCounters; ++k)
            m_last[std::size_t(k)] = kDefs[k].width == 2 ? be16(kDefs[k].at) : unsigned(b[std::size_t(kDefs[k].at)]);
        m_zero = m_total;
        m_zeroDuc = s.ducPacketsSent;
        m_have = true;
    }
    m_lastCount = s.count;
    m_ducNow = s.ducPacketsSent;
    if (s.valid) {
        for (int k = 0; k < kCounters; ++k) {
            if (layout < kDefs[k].since)
                continue;
            const unsigned v = kDefs[k].width == 2 ? be16(kDefs[k].at) : unsigned(b[std::size_t(kDefs[k].at)]);
            const unsigned mask = kDefs[k].width == 2 ? 0xffffu : 0xffu;
            unsigned dv = (v - m_last[std::size_t(k)]) & mask;
            // A step "backwards" by more than half the range is the radio
            // clearing the counter (buffer counters at every run = 0, all of
            // them at power-on), not a wrap: count from its new value.
            if (dv > mask / 2)
                dv = v;
            m_total[std::size_t(k)] += dv;
            m_last[std::size_t(k)] = v;
        }
        m_fcsHist.emplace_back(now, m_total[kBadFcs]);
        while (!m_fcsHist.empty() && now - m_fcsHist.front().first > 60000)
            m_fcsHist.pop_front();
    }
    auto d = [&](int k) { return m_total[std::size_t(k)] - m_zero[std::size_t(k)]; };

    // Head: is the radio talking, which layout.
    if (!s.valid) {
        m_head->setText(tr("<span style='color:%1'>No status from the radio yet.</span>").arg(kAmber));
    } else {
        // Build 1086 (operator, 16.12): nothing after the packet count.
        m_head->setText(tr("Radio status: layout <b>v%1</b>%2, packets %3")
                            .arg(layout)
                            .arg(layout == 0 ? tr(" (firmware without diagnostics)") : QString())
                            .arg(s.count));
    }

    // Ethernet.
    if (layout < 3) {
        m_eth->setText(tr("Not in this firmware (needs layout 3 or later)."));
    } else {
        double perMin = 0.0;
        if (m_fcsHist.size() >= 2) {
            const double span = double(m_fcsHist.back().first - m_fcsHist.front().first) / 60000.0;
            if (span > 0.05)
                perMin = double(m_fcsHist.back().second - m_fcsHist.front().second) / span;
        }
        const unsigned long long pk = m_ducNow - m_zeroDuc;
        m_eth->setText(
            tr("Frames with a bad FCS (no PHY error): %1 &nbsp;(%2 per minute; since power-on %3)<br>"
               "Frames with PHY RXER: %4 &nbsp;(since power-on %5)<br>"
               "Packets dropped: TX I/Q %6, audio %7, commands not applied %8<br>"
               "I/Q packets sent: %9, errors (FCS + RXER) per 1000 packets: <b>%10</b>")
                .arg(cnt(d(kBadFcs))).arg(perMin, 0, 'f', 1).arg(be16(24))
                .arg(cnt(d(kRxer))).arg(be16(26))
                .arg(cnt(d(kIqDropped))).arg(cnt(d(kAudioDropped))).arg(cnt(d(kCmdNotApplied)))
                .arg(pk)
                .arg(pk ? QString::number(1000.0 * double(d(kBadFcs) + d(kRxer)) / double(pk), 'f', 2)
                        : QStringLiteral("--")));
    }

    // PHY.
    if (layout < 6) {
        m_phy->setText(tr("Not in this firmware (needs layout 6 or later)."));
    } else {
        const int eee = b[12], gs = b[13];
        QString eeeText = (eee & 0x06)
            ? tr("<span style='color:%1'><b>on at the PC</b> (%2%3)</span> -- turn it off in the NIC properties")
                  .arg(kRed)
                  .arg((eee & 0x04) ? QStringLiteral("1000BASE-T ") : QString())
                  .arg((eee & 0x02) ? QStringLiteral("100BASE-TX") : QString())
            : tr("off at the PC");
        auto ok = [](bool v) {
            return v ? QStringLiteral("<span style='color:%1'>OK</span>").arg(kGreen)
                     : QStringLiteral("<span style='color:%1'><b>NOT OK</b></span>").arg(kRed);
        };
        QString xtal = tr("--");
        if (layout >= 7) {
            const int dev = int(std::int16_t(be16(53)));
            const double ppm = dev * 8.0 / 125.0;
            const QString col = std::abs(ppm) > 50.0 ? kRed : std::abs(ppm) > 25.0 ? kAmber : kGreen;
            xtal = tr("<span style='color:%1'><b>%2 ppm</b></span> (%3 Hz; 1000BASE-T allows ±50 ppm)")
                       .arg(col).arg(ppm, 0, 'f', 2).arg(dev * 8);
        }
        m_phy->setText(tr("1000BASE-T idle errors: %1 &nbsp;(since power-on %2) -- growth: line / PHY supply<br>"
                          "KSZ9031 receive errors: %3 &nbsp;(since power-on %4)<br>"
                          "EEE: %5<br>"
                          "1000BASE-T: radio is clock %6, local receiver %7, remote %8%9<br>"
                          "PHY crystal (125 MHz against the radio's 122.88 MHz): %10")
                           .arg(cnt(d(kPhyIdle))).arg(be16(8))
                           .arg(cnt(d(kPhyRx))).arg(be16(10))
                           .arg(eeeText)
                           .arg((gs & 0x40) ? tr("master") : tr("slave"))
                           .arg(ok(gs & 0x20)).arg(ok(gs & 0x10))
                           .arg((gs & 0x80) ? tr(", <span style='color:%1'><b>master/slave fault</b></span>")
                                                  .arg(kRed)
                                            : QString())
                           .arg(xtal));
    }

    // Buffers.
    if (layout < 1) {
        m_buf->setText(tr("Not in this firmware (needs layout 1 or later)."));
    } else {
        const int txLvl = int(be16(32)), spkLvl = int(be16(38));
        const bool txRun = b[46] & 0x01, spkRun = b[46] & 0x02;
        if (txRun)
            m_txLevels.emplace_back(now, txLvl);
        if (spkRun)
            m_spkLevels.emplace_back(now, spkLvl);
        for (auto* q : {&m_txLevels, &m_spkLevels})
            while (!q->empty() && now - q->front().first > 5000)
                q->pop_front();
        auto range = [](const std::deque<std::pair<long long, int>>& q) {
            if (q.empty())
                return QStringLiteral("--");
            int lo = q.front().second, hi = lo;
            for (const auto& p : q) {
                lo = std::min(lo, p.second);
                hi = std::max(hi, p.second);
            }
            return QStringLiteral("%1..%2").arg(lo).arg(hi);
        };
        m_buf->setText(tr("Transmitter: %1, level <b>%2</b> of 8192 (last 5 s %3; normal 6000..6200)<br>"
                          "&nbsp;&nbsp;underflows %4, samples dropped (full) %5<br>"
                          "Speaker: %6, level <b>%7</b> of 2048 (last 5 s %8; normal 700..1100)<br>"
                          "&nbsp;&nbsp;fades %9, reads from empty %10, samples dropped %11")
                           .arg(txRun ? tr("running") : tr("stopped")).arg(txLvl).arg(range(m_txLevels))
                           .arg(cnt(d(kTxEmpty))).arg(cnt(d(kTxOverflow)))
                           .arg(spkRun ? tr("playing") : tr("stopped"))
                           .arg(digitField(QString::number(spkLvl), 4))   // builds 1086, 1087
                           .arg(range(m_spkLevels))
                           .arg(cnt(d(kSpkFades))).arg(cnt(d(kSpkEmptyReads))).arg(cnt(d(kSpkOverflow))));
    }

    // Codec.
    if (layout < 2) {
        m_codec->setText(tr("Not in this firmware (needs layout 2 or later)."));
    } else {
        m_codec->setText(tr("Codec clock PLL lock losses: %1 &nbsp;(since power-on %2, should be 0)<br>"
                            "TLV320 SPI writes: %3 &nbsp;(since power-on %4; 8 after power-on, "
                            "+2 per mic settings change)")
                             .arg(cnt(d(kPllLoss))).arg(int(b[51]))
                             .arg(d(kCodecWrites)).arg(int(b[52])));
    }

    // 10 MHz reference (layout v9, bytes 28-29; operator 06.11: its own group,
    // everything shown also with no signal at the input): the 10 MHz input's
    // periods in one second of the 122.88 MHz clock, minus 10 000 000;
    // signed, 1 = 1 Hz = 0.1 ppm; -32768 = no 10 MHz at the input.
    if (layout < 9) {
        m_ref->setText(tr("Not in this firmware (needs layout 9 or later)."));
    } else {
        constexpr int kNoSignal = -32768;
        const int v = int(std::int16_t(be16(28)));
        m_ref10M.emplace_back(now, v);
        while (!m_ref10M.empty() && now - m_ref10M.front().first > 5000)
            m_ref10M.pop_front();
        int lo = 0, hi = 0, nSig = 0;
        for (const auto& p : m_ref10M) {
            if (p.second == kNoSignal)
                continue;
            lo = nSig ? std::min(lo, p.second) : p.second;
            hi = nSig ? std::max(hi, p.second) : p.second;
            ++nSig;
        }
        const int state = v == kNoSignal ? -1 : (std::abs(v) <= 1 ? 0 : 1);
        if (state != m_refState) {
            if (m_refState != -2)
                ++m_refChanges;
            m_refState = state;
            m_refSinceMs = now;
        }
        const QString status = state < 0
            ? tr("<span style='color:%1'><b>no signal</b></span> at the 10 MHz input").arg(kAmber)
            : state == 0 ? tr("<span style='color:%1'><b>locked</b></span>").arg(kGreen)
                         : tr("<span style='color:%1'><b>NOT locked</b></span>").arg(kRed);
        const QString reading = state < 0
            ? tr("%1 (no signal code)").arg(v)
            : tr("<b>%1%2 Hz</b> at 10 MHz = %1%3 ppm").arg(v > 0 ? QStringLiteral("+") : QString())
                  .arg(v).arg(v * 0.1, 0, 'f', 1);
        const QString range = nSig
            ? tr("%1..%2 Hz (%3 of %4 readings with a signal)").arg(lo).arg(hi).arg(nSig).arg(m_ref10M.size())
            : tr("-- (no signal in all %1 readings)").arg(m_ref10M.size());
        // The 122.88 MHz clock against the reference: v Hz at 10 MHz is
        // 12.288 v Hz at 122.88 MHz.
        const QString clock = state < 0
            ? tr("runs on the radio's own oscillator (nothing to compare it with)")
            : state == 0 ? tr("follows the 10 MHz reference")
                         : tr("%1%2 Hz from the reference (%1%3 ppm)")
                               .arg(v > 0 ? QStringLiteral("+") : QString())
                               .arg(v * 12.288, 0, 'f', 1).arg(v * 0.1, 0, 'f', 1);
        m_ref->setText(tr("State: %1 &nbsp;(for %2 s; %3 changes since this window opened)<br>"
                          "Reading (bytes 28-29): %4<br>"
                          "Last 5 s: %5<br>"
                          "122.88 MHz clock: %6")
                           .arg(status).arg((now - m_refSinceMs) / 1000).arg(m_refChanges)
                           .arg(reading).arg(range).arg(clock));
    }

    // "Count 4000 packets".
    if (m_counting) {
        const unsigned long long n = s.ducPacketsSent - m_countBaseDuc;
        auto e = [&](int k) { return m_total[std::size_t(k)] - m_countBase[std::size_t(k)]; };
        if (!s.mox) {
            m_counting = false;
            m_count->setEnabled(true);
            logLine(tr("Count: aborted (transmission stopped after %1 packets).").arg(n));
        } else if (n >= kCountPackets) {
            logLine(tr("Count: %1 packets at drive %2%3: FCS %4, RXER %5, I/Q dropped %6, audio %7 -- "
                       "%8 errors per 1000 packets%9")
                        .arg(n).arg(m_countDrive)
                        .arg(m_countDrive != s.drive ? tr(" (changed, now %1)").arg(s.drive) : QString())
                        .arg(e(kBadFcs)).arg(e(kRxer)).arg(e(kIqDropped)).arg(e(kAudioDropped))
                        .arg(1000.0 * double(e(kBadFcs) + e(kRxer)) / double(n), 0, 'f', 2)
                        .arg(layout >= 6 ? tr("; PHY: idle errors %1, receive errors %2")
                                               .arg(e(kPhyIdle)).arg(e(kPhyRx))
                                         : QString()));
            m_counting = false;
            m_count->setEnabled(true);
        }
    }
}

}  // namespace AetherSDR
