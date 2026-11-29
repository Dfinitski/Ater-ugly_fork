#include "SmartCatSession.h"
#include "LogManager.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QAbstractSocket>
#include <QTimer>

namespace AetherSDR {

SmartCatSession::SmartCatSession(QIODevice* socket, RadioModel* model,
                                 int vfoA, int vfoB, bool flexExtensions,
                                 QObject* parent, bool ownsDevice)
    : QObject(parent)
    , m_protocol(model, vfoA, vfoB, flexExtensions)
    , m_socket(socket)
    , m_model(model)
{
    connect(socket, &QIODevice::readyRead, this, &SmartCatSession::onReadyRead);
    if (auto* tcp = qobject_cast<QAbstractSocket*>(socket))
        connect(tcp, &QAbstractSocket::disconnected, this, &SmartCatSession::onDisconnected);
    if (ownsDevice)
        socket->setParent(this);
}

SmartCatSession::~SmartCatSession()
{
    setAI(0);
    m_protocol.releasePtt();
}

void SmartCatSession::send(const QString& data)
{
    if (m_socket && m_socket->isOpen())
        m_socket->write(data.toUtf8());
}

void SmartCatSession::onReadyRead()
{
    m_buffer.append(m_socket->readAll());

    int pos;
    while ((pos = m_buffer.indexOf(';')) >= 0) {
        QString cmd = QString::fromUtf8(m_buffer.left(pos)).trimmed();
        m_buffer.remove(0, pos + 1);
        if (cmd.isEmpty()) continue;

        // AI enable/disable — handled at session level to wire/unwire signals
        const QString upper = cmd.toUpper();
        // Build 895: AI2 / AI3 (what TS-2000 loggers send) turned the push
        // OFF -- only "AI1" counted. Any non-zero level is on, as in Thetis.
        if (upper.left(2) == "AI" && upper.size() > 2) {
            bool ok = false;
            const int val = upper.mid(2).toInt(&ok);
            setAI(ok ? val : 0);
            continue;
        }
        if (upper.left(4) == "ZZAI" && upper.size() > 4) {
            bool ok = false;
            const int val = upper.mid(4).toInt(&ok);
            setAI(ok ? val : 0);
            continue;
        }

        QString resp = m_protocol.processCommand(cmd);
        if (!resp.isEmpty()) {
            qCDebug(lcCat) << "SmartCAT" << cmd << "->" << resp.left(40);
            send(resp);
        } else {
            qCDebug(lcCat) << "SmartCAT" << cmd << "(set)";
        }
    }
}

void SmartCatSession::onDisconnected()
{
    m_protocol.releasePtt();
    emit sessionEnded(this);
}

// ── AI mode — async frequency / mode push ───────────────────────────────────
// ANAN fork build 895: polled instead of wired to VFO A's signals at the
// moment AI arrived. The wiring was lost when AI came before the radio was
// connected (no slice yet: nothing was ever connected) or when the receivers
// were rebuilt; VFO B was never reported.

void SmartCatSession::setAI(int level)
{
    const bool on = level > 0;
    m_protocol.setAiLevel(on ? level : 0);
    m_protocol.setAiEnabled(on);
    if (m_aiEnabled == on) return;
    m_aiEnabled = on;
    if (on) {
        // What the client has now (it read it, or is about to): only changes
        // from here on are pushed.
        SliceModel* a = m_protocol.catSliceA();
        SliceModel* b = m_protocol.catSliceB();
        m_aiLastA = a ? SmartCatProtocol::freqField(a->frequency()) : QString();
        m_aiLastB = b ? SmartCatProtocol::freqField(b->frequency()) : QString();
        m_aiLastMode = a ? SmartCatProtocol::modeToKenwood(a->mode()) : QString();
        if (!m_aiTimer) {
            m_aiTimer = new QTimer(this);
            m_aiTimer->setInterval(50);
            connect(m_aiTimer, &QTimer::timeout, this, &SmartCatSession::aiTick);
        }
        m_aiTimer->start();
    } else if (m_aiTimer) {
        m_aiTimer->stop();
    }
}

void SmartCatSession::aiTick()
{
    if (!m_aiEnabled || !m_model)
        return;
    if (SliceModel* a = m_protocol.catSliceA()) {
        const QString f = SmartCatProtocol::freqField(a->frequency());
        if (f != m_aiLastA) {
            m_aiLastA = f;
            send("FA" + f + ";");
        }
        const QString md = SmartCatProtocol::modeToKenwood(a->mode());
        if (md != m_aiLastMode) {
            m_aiLastMode = md;
            send("MD" + md + ";");
        }
    }
    if (SliceModel* b = m_protocol.catSliceB()) {
        const QString f = SmartCatProtocol::freqField(b->frequency());
        if (f != m_aiLastB) {
            m_aiLastB = f;
            send("FB" + f + ";");
        }
    }
}

} // namespace AetherSDR
