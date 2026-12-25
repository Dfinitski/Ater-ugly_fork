// AetherSDR, build 1135: the WSJT-X UDP protocol, the client side (see FtUdp.h).
#include "FtUdp.h"

#include <QDataStream>
#include <QDebug>
#include <QHostInfo>
#include <QTimer>
#include <QUdpSocket>

namespace {

const quint32 kMagic = 0xadbccbdau;
const quint32 kMaxSchema = 3;           // Qt_5_4 (NetworkMessage::Builder::schema_number)
const int kPulseSec = 15;               // NetworkMessage::pulse

// (prefixed: Status, Decode, ... are also names of this class's members)
enum Type : quint32 {
    MtHeartbeat = 0, MtStatus = 1, MtDecode = 2, MtClear = 3, MtReply = 4, MtQSOLogged = 5, MtClose = 6,
    MtReplay = 7, MtHaltTx = 8, MtFreeText = 9, MtWSPRDecode = 10, MtLocation = 11, MtLoggedADIF = 12,
    MtHighlightCallsign = 13, MtSwitchConfiguration = 14, MtConfigure = 15, MtAnnotationInfo = 16
};

QDataStream::Version qtVersion(quint32 schema)
{
    return schema <= 2 ? QDataStream::Qt_5_2 : QDataStream::Qt_5_4;
}

// one message being written: the header, then the fields (operator <<)
struct Out
{
    QByteArray buf;
    QDataStream s;
    Out(quint32 schema, quint32 type, const QString &id) : s(&buf, QIODevice::WriteOnly)
    {
        s.setVersion(qtVersion(schema));
        s << kMagic << schema << type << id.toUtf8();
    }
};

}  // namespace

FtUdp::FtUdp(const QString &id_, const QString &version_, const QString &revision_, QObject *parent)
    : QObject(parent), id(id_), version(version_), revision(revision_)
{
    sock = new QUdpSocket(this);
    connect(sock, &QUdpSocket::readyRead, this, &FtUdp::onReadyRead);
    hbTimer = new QTimer(this);
    hbTimer->setInterval(kPulseSec * 1000);
    connect(hbTimer, &QTimer::timeout, this, &FtUdp::heartbeat);
}

FtUdp::~FtUdp() = default;

QString FtUdp::serverText() const
{
    return isOn() ? QString("%1:%2").arg(server.toString()).arg(port) : QString("off");
}

void FtUdp::setServer(const QString &host, quint16 port_, int ttl_)
{
    const QString h = host.trimmed();
    QHostAddress a;
    if(!h.isEmpty() && !a.setAddress(h))
    {
        // a name: looked up once, now (a server on this PC is 127.0.0.1)
        const QHostInfo hi = QHostInfo::fromName(h);
        for(const QHostAddress &x : hi.addresses())
            if(x.protocol() == QAbstractSocket::IPv4Protocol)
            {
                a = x;
                break;
            }
        if(a.isNull())
            emit error(QString("WSJT-X UDP: the server %1 not found").arg(h));
    }
    if(!a.isNull() && a == QHostAddress::Broadcast)
    {
        emit error("WSJT-X UDP: IPv4 broadcast is not supported (as WSJT-X): the loop-back address, a host or a multicast group");
        a.clear();
    }
    const bool changed = (a != server || port_ != port);
    server = a;
    port = (a.isNull() ? 0 : port_);
    ttl = qBound(1, ttl_, 255);
    if(!changed)
        return;
    lastSent.clear();
    lastStatus.clear();
    schema = 2;
    if(!isOn())
    {
        hbTimer->stop();
        sock->close();
        return;
    }
    if(sock->state() != QAbstractSocket::BoundState)
    {
        // our own port (any): the server answers to it
        if(!sock->bind(QHostAddress::AnyIPv4, 0))
            emit error("WSJT-X UDP: " + sock->errorString());
    }
    if(server.isMulticast())
        sock->setSocketOption(QAbstractSocket::MulticastTtlOption, ttl);
    qInfo().noquote() << "FT: WSJT-X UDP to" << serverText() << "as" << id;
    hbTimer->start();
    heartbeat();                        // at once (the schema is agreed with it)
}

void FtUdp::send(const QByteArray &m, bool allowDuplicate)
{
    if(!isOn())
        return;
    if(!allowDuplicate && m == lastSent)
        return;                         // (as MessageClient: no duplicates)
    if(sock->writeDatagram(m, server, port) < 0)
        qDebug().noquote() << "FT: WSJT-X UDP send:" << sock->errorString();
    lastSent = m;
}

void FtUdp::heartbeat()
{
    if(!isOn())
        return;
    Out o(schema, MtHeartbeat, id);
    o.s << kMaxSchema << version.toUtf8() << revision.toUtf8();
    send(o.buf, true);
}

void FtUdp::closeDown()
{
    if(!isOn())
        return;
    Out o(schema, MtClose, id);
    send(o.buf, true);
    lastStatus.clear();
}

void FtUdp::status(const Status &st, bool force)
{
    if(!isOn())
        return;
    Out o(schema, MtStatus, id);
    o.s << st.dialHz << st.mode.toUtf8() << st.dxCall.toUtf8() << st.report.toUtf8() << st.txMode.toUtf8()
        << st.txEnabled << st.transmitting << st.decoding << st.rxDf << st.txDf << st.deCall.toUtf8()
        << st.deGrid.toUtf8() << st.dxGrid.toUtf8() << st.txWatchdog << st.subMode.toUtf8()
        << st.fastMode << st.specialOp << st.freqTolerance << st.trPeriod << st.configName.toUtf8()
        << st.txMessage.toUtf8();
    if(!force && o.buf == lastStatus)
        return;
    lastStatus = o.buf;
    send(o.buf, true);
}

void FtUdp::decode(bool isNew, const QTime &time, qint32 snr, double dt, quint32 df, const QString &mode,
                   const QString &message, bool lowConfidence, bool offAir)
{
    if(!isOn())
        return;
    Out o(schema, MtDecode, id);
    o.s << isNew << time << snr << dt << df << mode.toUtf8() << message.toUtf8() << lowConfidence << offAir;
    send(o.buf, !isNew);                // (a replay may repeat)
}

void FtUdp::wsprDecode(bool isNew, const QTime &time, qint32 snr, double dt, quint64 freqHz, qint32 drift,
                       const QString &call, const QString &grid, qint32 dbm, bool offAir)
{
    if(!isOn())
        return;
    Out o(schema, MtWSPRDecode, id);
    o.s << isNew << time << snr << dt << freqHz << drift << call.toUtf8() << grid.toUtf8() << dbm << offAir;
    send(o.buf, !isNew);
}

void FtUdp::clear()
{
    if(!isOn())
        return;
    Out o(schema, MtClear, id);
    send(o.buf, true);
}

void FtUdp::qsoLogged(const QDateTime &off, const QString &dxCall, const QString &dxGrid, quint64 txFreqHz,
                      const QString &mode, const QString &rptSent, const QString &rptRcvd, const QString &txPower,
                      const QString &comments, const QString &name, const QDateTime &on, const QString &opCall,
                      const QString &myCall, const QString &myGrid, const QString &exchSent, const QString &exchRcvd,
                      const QString &propMode)
{
    if(!isOn())
        return;
    Out o(schema, MtQSOLogged, id);
    o.s << off << dxCall.toUtf8() << dxGrid.toUtf8() << txFreqHz << mode.toUtf8() << rptSent.toUtf8()
        << rptRcvd.toUtf8() << txPower.toUtf8() << comments.toUtf8() << name.toUtf8() << on << opCall.toUtf8()
        << myCall.toUtf8() << myGrid.toUtf8() << exchSent.toUtf8() << exchRcvd.toUtf8() << propMode.toUtf8();
    send(o.buf, true);
}

void FtUdp::loggedAdif(const QByteArray &adifRecord)
{
    if(!isOn())
        return;
    Out o(schema, MtLoggedADIF, id);
    // a valid ADIF file of one record (as MessageClient::logged_ADIF)
    const QByteArray adif = QByteArray("\n<adif_ver:5>3.1.0\n<programid:") + QByteArray::number(id.toUtf8().size())
                            + ">" + id.toUtf8() + "\n<EOH>\n" + adifRecord.trimmed();
    o.s << adif;
    send(o.buf, true);
}

void FtUdp::onReadyRead()
{
    while(sock->hasPendingDatagrams())
    {
        QByteArray d;
        d.resize(int(sock->pendingDatagramSize()));
        if(sock->readDatagram(d.data(), d.size()) >= 0)
            parse(d);
    }
}

void FtUdp::parse(const QByteArray &d)
{
    QDataStream in(d);
    quint32 magic = 0, sch = 0, type = 0;
    in >> magic >> sch;
    if(in.status() != QDataStream::Ok || magic != kMagic || sch < 1 || sch > kMaxSchema)
        return;                         // not a message of the protocol (or a schema not known)
    in.setVersion(sch <= 1 ? QDataStream::Qt_5_0 : qtVersion(sch));
    QByteArray rid;
    in >> type >> rid;
    if(in.status() != QDataStream::Ok)
        return;
    if(schema < sch)
        schema = sch;                   // the server's (one time, as MessageClient)
    if(!accept)
        return;                         // (as WSJT-X: "Accept UDP requests" off -- nothing done)
    // fields missing at the end (an older server) are taken as their defaults: ReadPastEnd is
    // accepted, ReadCorruptData is not
    auto ok = [&in]() { return in.status() != QDataStream::ReadCorruptData; };
    switch(type)
    {
    case MtClear:
    {
        quint8 window = 0;
        in >> window;
        if(ok())
            emit clearRequested(window);
        break;
    }
    case MtReply:
    {
        QTime time;
        qint32 snr = 0;
        double dt = 0;
        quint32 df = 0;
        QByteArray mode, message;
        bool low = false;
        quint8 mods = 0;
        in >> time >> snr >> dt >> df >> mode >> message >> low >> mods;
        if(ok())
            emit replyRequested(time, snr, dt, df, QString::fromUtf8(mode), QString::fromUtf8(message), low, mods);
        break;
    }
    case MtClose:
        lastSent.clear();
        emit closeRequested();
        break;
    case MtReplay:
        lastSent.clear();
        emit replayRequested();
        break;
    case MtHaltTx:
    {
        bool autoOnly = false;
        in >> autoOnly;
        if(ok())
            emit haltTxRequested(autoOnly);
        break;
    }
    case MtFreeText:
    {
        QByteArray text;
        bool sendIt = true;
        in >> text >> sendIt;
        if(ok())
            emit freeTextRequested(QString::fromUtf8(text), sendIt);
        break;
    }
    case MtLocation:
    {
        QByteArray loc;
        in >> loc;
        if(ok())
            emit locationRequested(QString::fromUtf8(loc));
        break;
    }
    case MtHighlightCallsign:
    {
        QByteArray call;
        QColor bg, fg;                  // (invalid by default: the highlight off)
        bool lastOnly = false;
        in >> call >> bg >> fg >> lastOnly;
        if(ok() && !call.isEmpty())
            emit highlightRequested(QString::fromUtf8(call), bg, fg, lastOnly);
        break;
    }
    case MtSwitchConfiguration:
    {
        QByteArray name;
        in >> name;
        if(ok())
            emit switchConfigurationRequested(QString::fromUtf8(name));
        break;
    }
    case MtConfigure:
    {
        QByteArray mode, subMode, dxCall, dxGrid;
        quint32 ftol = kNone, tr = kNone, rxDf = kNone;
        bool fast = false, gen = false;
        in >> mode >> ftol >> subMode >> fast >> tr >> rxDf >> dxCall >> dxGrid >> gen;
        if(ok())
            emit configureRequested(QString::fromUtf8(mode), ftol, QString::fromUtf8(subMode), fast, tr, rxDf,
                                    QString::fromUtf8(dxCall), QString::fromUtf8(dxGrid), gen);
        break;
    }
    case MtAnnotationInfo:
    {
        QByteArray dxCall;
        bool provided = false;
        quint32 order = 0;
        in >> dxCall >> provided >> order;
        if(ok())
            emit annotationRequested(QString::fromUtf8(dxCall), provided, qMin<quint32>(order, 50000));
        break;
    }
    default:
        break;                          // Heartbeat of the server and the types not known: nothing
    }
}
