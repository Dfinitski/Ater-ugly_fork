#include "RttyLogDialog.h"

#include <QDateTime>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QTimeZone>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {
QDateTimeEdit* utcEdit(qint64 ms)
{
    auto* e = new QDateTimeEdit;
    e->setTimeZone(QTimeZone::UTC);
    e->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"));
    e->setDateTime(QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC));
    return e;
}
} // namespace

RttyLogDialog::RttyLogDialog(const FtLog::Qso& q, QWidget* parent)
    : QDialog(parent), m_q(q)
{
    setWindowTitle(QStringLiteral("Log the RTTY QSO"));
    auto* v = new QVBoxLayout(this);
    auto* f = new QFormLayout;
    v->addLayout(f);

    m_call = new QLineEdit(q.call);
    m_call->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9/]{1,16}")), m_call));
    f->addRow(QStringLiteral("Call:"), m_call);
    m_sent = new QLineEdit(q.rstSent);
    f->addRow(QStringLiteral("RST sent:"), m_sent);
    m_rcvd = new QLineEdit(q.rstRcvd);
    f->addRow(QStringLiteral("RST rcvd:"), m_rcvd);
    m_name = new QLineEdit(q.name);
    f->addRow(QStringLiteral("Name:"), m_name);
    m_qth = new QLineEdit(q.qth);
    f->addRow(QStringLiteral("QTH:"), m_qth);
    m_grid = new QLineEdit(q.grid);
    m_grid->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("([A-Ra-r]{2}[0-9]{2}([A-Xa-x]{2})?)?")), m_grid));
    f->addRow(QStringLiteral("Locator:"), m_grid);
    m_comment = new QLineEdit(q.comment);
    f->addRow(QStringLiteral("Comment:"), m_comment);
    m_on = utcEdit(q.onMs);
    f->addRow(QStringLiteral("Start:"), m_on);
    m_off = utcEdit(q.offMs);
    f->addRow(QStringLiteral("End:"), m_off);
    m_freq = new QDoubleSpinBox;
    m_freq->setRange(0.0, 10000.0);
    m_freq->setDecimals(6);
    m_freq->setSuffix(QStringLiteral(" MHz"));
    m_freq->setValue(q.freqHz / 1e6);
    f->addRow(QStringLiteral("Frequency:"), m_freq);
    m_power = new QDoubleSpinBox;
    m_power->setRange(0.0, 10000.0);
    m_power->setDecimals(1);
    m_power->setSuffix(QStringLiteral(" W"));
    m_power->setSpecialValueText(QStringLiteral("not known"));
    m_power->setValue(q.powerW);
    f->addRow(QStringLiteral("Power:"), m_power);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Log"));
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
    // No call: nothing to log.
    const auto okState = [this, bb] {
        bb->button(QDialogButtonBox::Ok)->setEnabled(!m_call->text().trimmed().isEmpty());
    };
    connect(m_call, &QLineEdit::textChanged, this, okState);
    okState();
    if (q.call.isEmpty())
        m_call->setFocus();
    else
        m_rcvd->setFocus();
}

FtLog::Qso RttyLogDialog::qso() const
{
    FtLog::Qso q = m_q;
    q.call = m_call->text().trimmed().toUpper();
    q.rstSent = m_sent->text().trimmed();
    q.rstRcvd = m_rcvd->text().trimmed();
    q.name = m_name->text().trimmed();
    q.qth = m_qth->text().trimmed();
    QString g = m_grid->text().trimmed();
    if (g.size() >= 4)
        g = g.left(2).toUpper() + g.mid(2, 2) + g.mid(4).toLower();
    q.grid = g;
    q.comment = m_comment->text().trimmed();
    q.onMs = m_on->dateTime().toMSecsSinceEpoch();
    q.offMs = m_off->dateTime().toMSecsSinceEpoch();
    if (q.offMs < q.onMs)
        q.offMs = q.onMs;
    q.freqHz = qRound64(m_freq->value() * 1e6);
    q.powerW = m_power->value();
    return q;
}

} // namespace AetherSDR
