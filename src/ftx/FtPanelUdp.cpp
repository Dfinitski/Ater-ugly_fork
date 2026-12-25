// AetherSDR, build 1135: the FTX window and the UDP protocol of WSJT-X (FtUdp.h) -- what
// WSJT-X's main window (widgets/mainwindow.cpp of WSJT-X 3.0) sends its server and does with
// the server's requests, here:
//   - out: Heartbeat, Status (when it changes: checked with the clock of the window, 5 a
//     second), Decode / WSPR Decode (each decode shown), Clear (Clear, the end of FTX), QSO
//     Logged + Logged ADIF (the QSO written to the log), Close (the end of FTX);
//   - in, with "Accept UDP requests" on: Reply (as a double click on that decode), Halt Tx,
//     Free Text (Tx5), Location (my locator for the session), Highlight Callsign (the colours of
//     the message cell), Replay, Clear, Configure (mode, Rx DF, DX call and locator, the
//     messages), Close (FTX off); Switch Configuration and Annotation Info: none here.
#include "FtPanel.h"
#include "core/ForkBuild.h"

#include <QtWidgets>
#include <QRegularExpression>
#include <QSettings>
#include <cmath>

QString FtPanel::udpModeName(int mode)
{
    return mode == FtUnit::FT4 ? QString("FT4") : mode == FtUnit::WSPR ? QString("WSPR") : QString("FT8");
}

QString FtPanel::udpModeChar(int mode)
{
    return mode == FtUnit::FT4 ? QString("+") : QString("~");
}

void FtPanel::buildUdpUi(QGridLayout *g, int row)
{
    chbUdp = new QCheckBox("WSJT-X UDP:");
    chbUdp->setToolTip("The UDP protocol of WSJT-X (as WSJT-X, JTDX, MSHV): the decodes, the state and the QSOs\n"
                       "logged to a logger or its companion (JTAlert, Log4OM, GridTracker, DXKeeper, ...).\n"
                       "The server: its address (127.0.0.1: on this PC; a multicast group such as 224.0.0.1:\n"
                       "several programs at once) and its port (2237 as WSJT-X).");
    g->addWidget(chbUdp, row, 0);
    QHBoxLayout *h = new QHBoxLayout;
    h->setSpacing(4);
    leUdpHost = new QLineEdit;
    leUdpHost->setFixedWidth(100);
    leUdpHost->setPlaceholderText("127.0.0.1");
    leUdpHost->setToolTip("The UDP server: an address, a multicast group or a host name");
    sbUdpPort = new QSpinBox;
    sbUdpPort->setRange(1, 65535);
    sbUdpPort->setFixedWidth(70);
    sbUdpPort->setToolTip("The port of the UDP server (WSJT-X: 2237)");
    h->addWidget(leUdpHost);
    h->addWidget(sbUdpPort);
    h->addStretch(1);
    g->addLayout(h, row, 1);
    chbUdpAccept = new QCheckBox("Accept UDP requests");
    chbUdpAccept->setToolTip("As WSJT-X \"Accept UDP requests\": the server may answer a station (as a double click\n"
                             "on its decode), stop the transmission, set the free text (Tx5) and send it, set my\n"
                             "locator for this session, highlight callsigns, ask for the decodes again, clear\n"
                             "them, set the mode, the RX frequency, the DX call and locator, and end FTX.\n"
                             "Off: what it sends is ignored.");
    g->addWidget(chbUdpAccept, row, 2, 1, 2);

    udp = new FtUdp("AetherSDR", QCoreApplication::applicationVersion(),
                    QString("build %1").arg(AETHER_FORK_BUILD), this);
    connect(chbUdp, &QCheckBox::toggled, this, [this]() { udpApply(); });
    connect(chbUdpAccept, &QCheckBox::toggled, this, [this]() { udpApply(); });
    connect(leUdpHost, &QLineEdit::editingFinished, this, [this]() { udpApply(); });
    connect(sbUdpPort, &QSpinBox::editingFinished, this, [this]() { udpApply(); });
    // my own locator typed: a Location of the server is over
    connect(leGrid, &QLineEdit::textEdited, this, [this]() { udpGridSaved.clear(); });
    connect(udp, &FtUdp::error, this, [this](const QString &e) {
        qWarning().noquote() << "FT:" << e;
        lbStat->setText(e);
    });
    connect(udp, &FtUdp::replyRequested, this, &FtPanel::udpReply);
    connect(udp, &FtUdp::clearRequested, this, [this](int window) {
        if(!running)
            return;
        qInfo().noquote() << "FT: WSJT-X UDP Clear" << window;
        if(window == 0 || window == 2)
            pbClear->click();           // (no "Rx Frequency" window here: 1 is nothing)
    });
    connect(udp, &FtUdp::closeRequested, this, [this]() {
        if(!running)
            return;
        qInfo().noquote() << "FT: WSJT-X UDP Close: FTX off";
        close();                        // closeEvent -> closed() -> FTX off
    });
    connect(udp, &FtUdp::replayRequested, this, [this]() {
        if(!running)
            return;
        qInfo().noquote() << "FT: WSJT-X UDP Replay:" << udpDecs.size() << "decodes";
        for(const UdpDec &d : udpDecs)
        {
            if(d.wspr)
                udp->wsprDecode(false, d.time, d.snr, d.dt, d.freqHz, d.drift, d.call, d.grid, d.dbm, false);
            else
                udp->decode(false, d.time, d.snr, d.dt, d.df, d.mode, d.msg, d.low, false);
        }
        udpStatus(true);
    });
    connect(udp, &FtUdp::haltTxRequested, this, [this](bool autoOnly) {
        if(!running)
            return;
        qInfo().noquote() << "FT: WSJT-X UDP Halt Tx" << (autoOnly ? "(auto only)" : "(now)");
        if(autoOnly)
        {
            if(pbEnable->isChecked())
                pbEnable->setChecked(false);    // the transmission now ends as it is
        }
        else
            haltTx();
        lbStat->setText(autoOnly ? QString("UDP: Enable TX off (the server)") : QString("UDP: TX halted (the server)"));
        udpStatus();
    });
    connect(udp, &FtUdp::freeTextRequested, this, &FtPanel::udpFreeText);
    connect(udp, &FtUdp::locationRequested, this, &FtPanel::udpLocation);
    connect(udp, &FtUdp::highlightRequested, this, &FtPanel::udpHighlight);
    connect(udp, &FtUdp::switchConfigurationRequested, this, [this](const QString &name) {
        qInfo().noquote() << "FT: WSJT-X UDP Switch Configuration" << name << "- no configurations here";
        if(running)
            lbStat->setText(QString("UDP: configuration \"%1\" asked - this program has none").arg(name));
    });
    connect(udp, &FtUdp::configureRequested, this,
            [this](QString mode, quint32, QString, bool, quint32, quint32 rxDf, QString dxCall, QString dxGrid, bool gen) {
        udpConfigure(mode, rxDf, dxCall, dxGrid, gen);
    });
    connect(udp, &FtUdp::annotationRequested, this, [](const QString &call, bool, quint32) {
        qDebug().noquote() << "FT: WSJT-X UDP Annotation Info" << call << "(Fox mode: none here)";
    });
}

void FtPanel::loadUdpSettings(QSettings &st)
{
    chbUdp->setChecked(st.value("UdpOn", true).toBool());
    leUdpHost->setText(st.value("UdpHost", "127.0.0.1").toString());
    sbUdpPort->setValue(st.value("UdpPort", 2237).toInt());
    chbUdpAccept->setChecked(st.value("UdpAccept", false).toBool());
}

void FtPanel::saveUdpSettings(QSettings &st)
{
    st.setValue("UdpOn", chbUdp->isChecked());
    st.setValue("UdpHost", leUdpHost->text().trimmed());
    st.setValue("UdpPort", sbUdpPort->value());
    st.setValue("UdpAccept", chbUdpAccept->isChecked());
}

void FtPanel::udpApply()
{
    if(!udp)
        return;
    udp->setAcceptRequests(chbUdpAccept->isChecked());
    if(!running || !chbUdp->isChecked())
    {
        if(udp->isOn())
        {
            udp->closeDown();
            udp->setServer(QString(), 0);
        }
        return;
    }
    const QString host = leUdpHost->text().trimmed().isEmpty() ? QString("127.0.0.1") : leUdpHost->text().trimmed();
    udp->setServer(host, quint16(sbUdpPort->value()));
    udpStatus(true);
}

void FtPanel::udpStatus(bool force)
{
    if(!udp || !udp->isOn() || !running)
        return;
    FtUdp::Status s;
    s.dialHz = quint64(dial > 0 ? dial : freqs[modeIndex(curMode)][bandOf[modeIndex(curMode)]]);
    s.mode = udpModeName(curMode);
    s.txMode = s.mode;
    s.dxCall = leDx->text().trimmed().toUpper();
    s.report = QString::number(sbRpt->value());
    s.txEnabled = pbEnable->isChecked();
    s.transmitting = txOn;
    s.decoding = udpDecoding;
    s.rxDf = quint32(qMax(0, rxFreq));
    s.txDf = quint32(qMax(0, txFreq));
    s.deCall = leCall->text().trimmed().toUpper();
    s.deGrid = leGrid->text().trimmed();
    s.dxGrid = leDxGrid->text().trimmed();
    s.txWatchdog = false;
    s.configName = "Default";
    s.txMessage = txOn ? txMsgNow : currentTxMsg();
    udp->status(s, force);
}

void FtPanel::udpDecoded(qint64 periodStartMs, int mode, const FtUnit::Decode &d, int row)
{
    udpHighlightRow(row);               // the highlights kept by the server
    UdpDec u;
    const QTime t = QDateTime::fromMSecsSinceEpoch(periodStartMs, Qt::UTC).time();
    u.wspr = (mode == FtUnit::WSPR);
    u.time = u.wspr ? QTime(t.hour(), t.minute()) : QTime(t.hour(), t.minute(), t.second());
    u.snr = d.snr;
    u.dt = d.dt;
    u.df = quint32(qMax(0, qRound(d.freq)));
    u.msg = d.msg.simplified();
    u.mode = udpModeChar(mode);
    u.low = d.nap && d.qual < 0.17f;    // (the '?' of WSJT-X)
    if(u.wspr)
    {
        // "K1ABC FN42 37", "<PJ4/K1ABC> FK52UD 37", "PJ4/K1ABC 37"; the AP column: the drift
        const QStringList w = u.msg.split(' ', Qt::SkipEmptyParts);
        u.call = w.value(0);
        if(w.size() >= 3)
        {
            u.grid = w[1];
            u.dbm = w[2].toInt();
        }
        else if(w.size() == 2)
            u.dbm = w[1].toInt();
        u.drift = d.bits;
        u.freqHz = quint64(qMax<qint64>(0, (dial > 0 ? dial : 0) + qRound(d.freq)));
    }
    udpDecs.append(u);
    while(udpDecs.size() > 1500)
        udpDecs.removeFirst();          // (as the band activity)
    if(!udp || !udp->isOn())
        return;
    if(u.wspr)
        udp->wsprDecode(true, u.time, u.snr, u.dt, u.freqHz, u.drift, u.call, u.grid, u.dbm, false);
    else
        udp->decode(true, u.time, u.snr, u.dt, u.df, u.mode, u.msg, u.low, false);
}

void FtPanel::udpCleared()
{
    udpDecs.clear();
    if(udp && udp->isOn())
        udp->clear();
}

void FtPanel::udpQsoLogged()
{
    if(!udp || !udp->isOn())
        return;
    const QDateTime off = QDateTime::fromMSecsSinceEpoch(qso.offMs, Qt::UTC);
    const QDateTime on = QDateTime::fromMSecsSinceEpoch(qso.onMs > 0 ? qso.onMs : qso.offMs, Qt::UTC);
    udp->qsoLogged(off, qso.call, qso.grid, quint64(qMax<qint64>(0, qso.freqHz)),
                   curMode == FtUnit::FT4 ? QString("FT4") : QString("FT8"), qso.rstSent, qso.rstRcvd,
                   qso.powerW > 0 ? QString::number(qso.powerW, 'f', 0) : QString(), QString(), QString(),
                   on, QString(), qso.myCall, qso.myGrid, QString(), QString(), QString());
    udp->loggedAdif(FtLog::record(qso).toUtf8());
    qInfo().noquote() << "FT: WSJT-X UDP QSO Logged" << qso.call << "to" << udp->serverText();
}

// Reply: as WSJT-X replyToCQ -- the decode it names exactly (time, dB, DT, Hz, message; an AP
// mark at the end of the message dropped), as a double click on it
void FtPanel::udpReply(QTime time, int snr, double dt, quint32 df, QString mode, QString message, bool, quint8 mods)
{
    if(!running || curMode == FtUnit::WSPR)
        return;
    static const QRegularExpression apMark("(?:\\?\\s)?(?:a[0-9]|q[0-9][0-9]?)$");
    QString text = message.trimmed();
    const int ap = text.lastIndexOf(apMark);
    if(ap >= 0)
        text = text.left(ap).trimmed();
    text = text.simplified();
    for(int r = twAct->rowCount() - 1; r >= 0; r--)
    {
        QTableWidgetItem *iu = twAct->item(r, 0), *is = twAct->item(r, 1), *id = twAct->item(r, 2),
                         *iff = twAct->item(r, 3), *im = twAct->item(r, 4), *ia = twAct->item(r, 5);
        if(!iu || !is || !id || !iff || !im || !iu->data(Qt::UserRole).isValid() || (ia && ia->text() == "TX"))
            continue;
        const QTime rt = QDateTime::fromMSecsSinceEpoch(iu->data(Qt::UserRole).toLongLong(), Qt::UTC).time();
        if(rt.hour() != time.hour() || rt.minute() != time.minute() || rt.second() != time.second())
            continue;
        if(is->text().toInt() != snr || iff->text().trimmed().toInt() != int(df)
           || fabs(id->text().toDouble() - dt) > 0.051 || im->text().simplified() != text)
            continue;
        qInfo().noquote() << "FT: WSJT-X UDP Reply to" << text << "mode" << mode << "modifiers" << mods;
        twAct->selectRow(r);
        twAct->scrollToItem(im);
        callStation(r);
        lbStat->setText(QString("UDP: answering %1 (the server)").arg(text));
        QApplication::alert(this);
        udpStatus();
        return;
    }
    qInfo().noquote() << "FT: WSJT-X UDP Reply ignored, decode not found:" << time.toString("HHmmss") << snr << dt << df << text;
}

void FtPanel::udpHighlightCell(QTableWidgetItem *it, const QColor &bg, const QColor &fg)
{
    if(!it)
        return;
    // the colours of the row kept once, to be given back
    if(!it->data(Qt::UserRole + 2).isValid())
    {
        it->setData(Qt::UserRole + 2, QVariant::fromValue(it->background()));
        it->setData(Qt::UserRole + 3, QVariant::fromValue(it->foreground()));
    }
    if(!bg.isValid() && !fg.isValid())
    {
        it->setBackground(it->data(Qt::UserRole + 2).value<QBrush>());
        it->setForeground(it->data(Qt::UserRole + 3).value<QBrush>());
        return;
    }
    it->setBackground(bg.isValid() ? QBrush(bg) : it->data(Qt::UserRole + 2).value<QBrush>());
    it->setForeground(fg.isValid() ? QBrush(fg) : it->data(Qt::UserRole + 3).value<QBrush>());
}

static bool udpRowHasCall(const QString &msg, const QString &call)
{
    const QStringList w = msg.split(' ', Qt::SkipEmptyParts);
    for(QString x : w)
        if(x.remove('<').remove('>').toUpper() == call)
            return true;
    return false;
}

void FtPanel::udpHighlight(const QString &callIn, const QColor &bg, const QColor &fg, bool lastOnly)
{
    const QString call = callIn.trimmed().toUpper();
    if(call.isEmpty() || call == "0")
        return;
    if(call == "CLEARALL!")
    {
        udpHl.clear();                  // (as WSJT-X: the cells shown keep their colours)
        return;
    }
    if(!lastOnly)
    {
        if(bg.isValid() || fg.isValid())
        {
            if(udpHl.contains(call) || udpHl.size() < 300)
                udpHl.insert(call, UdpHl{bg, fg});
        }
        else
            udpHl.remove(call);
    }
    for(int r = twAct->rowCount() - 1; r >= 0; r--)
    {
        QTableWidgetItem *iu = twAct->item(r, 0), *im = twAct->item(r, 4);
        if(!iu || !im || !iu->data(Qt::UserRole).isValid())
            continue;
        if(lastOnly && iu->data(Qt::UserRole).toLongLong() != lastPeriodShown)
            break;                      // the last period only
        if(udpRowHasCall(im->text(), call))
            udpHighlightCell(im, bg, fg);
    }
}

void FtPanel::udpHighlightRow(int row)
{
    if(udpHl.isEmpty())
        return;
    QTableWidgetItem *im = twAct->item(row, 4);
    if(!im)
        return;
    const QStringList w = im->text().split(' ', Qt::SkipEmptyParts);
    for(QString x : w)
    {
        const auto it = udpHl.constFind(x.remove('<').remove('>').toUpper());
        if(it != udpHl.constEnd())
        {
            udpHighlightCell(im, it->bg, it->fg);
            return;
        }
    }
}

// Location: my locator for this session (as WSJT-X locationChange: 4 or 6 characters, or
// "GRID:" and them); the locator of the settings is what is saved
void FtPanel::udpLocation(const QString &loc)
{
    QString g = loc.trimmed();
    if(g.size() > 6)
    {
        if(!g.toUpper().startsWith("GRID:"))
            return;
        g = g.mid(5).trimmed();
    }
    static const QRegularExpression rx("^[A-Ra-r]{2}[0-9]{2}([A-Xa-x]{2})?$");
    if(!rx.match(g).hasMatch())
    {
        qInfo().noquote() << "FT: WSJT-X UDP Location: not a locator:" << loc;
        return;
    }
    g = g.left(2).toUpper() + g.mid(2, 2) + g.mid(4).toLower();
    if(g == leGrid->text().trimmed())
        return;
    if(udpGridSaved.isNull())
        udpGridSaved = leGrid->text().trimmed();
    qInfo().noquote() << "FT: WSJT-X UDP Location" << g << "(the settings keep" << udpGridSaved << ")";
    leGrid->setText(g);
    applySettings();
    genMessages();
    lbStat->setText(QString("UDP: my locator %1 for this session (the server)").arg(g));
    udpStatus();
}

// Free Text: Tx5 (as WSJT-X: text and Send -- set and send it; text alone -- set it; Send
// alone -- send it as it is; neither -- clear it)
void FtPanel::udpFreeText(const QString &text, bool send)
{
    if(!running || curMode == FtUnit::WSPR)
        return;
    userAction();                       // (the watchdog, as tx_watchdog(false))
    if(!text.isEmpty())
        leTx[4]->setText(text.simplified().toUpper());
    if(send)
        selectTx(4);
    else if(text.isEmpty())
        leTx[4]->clear();
    Enc e;
    encodedNow(currentTxMsg(), e);
    qInfo().noquote() << "FT: WSJT-X UDP Free Text" << text << (send ? "(send)" : "");
    QApplication::alert(this);
    udpStatus();
}

// Configure: the mode, the RX frequency, the DX call and locator, the messages (the frequency
// tolerance, the sub-mode, fast and the T/R period: none here)
void FtPanel::udpConfigure(const QString &mode, quint32 rxDf, const QString &dxCall, const QString &dxGrid, bool generate)
{
    if(!running)
        return;
    qInfo().noquote() << "FT: WSJT-X UDP Configure" << mode << rxDf << dxCall << dxGrid << generate;
    const QString m = mode.trimmed().toUpper();
    if(m == "FT8" || m == "FT4" || m == "WSPR")
    {
        const int want = m == "FT4" ? FtUnit::FT4 : m == "WSPR" ? FtUnit::WSPR : FtUnit::FT8;
        if(want != curMode)
            setMode(want);
    }
    if(rxDf != FtUdp::kNone && rxDf >= 100 && rxDf <= 4000)
    {
        rxFreq = int(rxDf);
        applySettings();
        wfSettings();
    }
    if(!dxCall.trimmed().isEmpty())
        leDx->setText(dxCall.trimmed().toUpper());
    if(!dxGrid.trimmed().isEmpty())
    {
        const QString t = dxGrid.trimmed();
        leDxGrid->setText(t.left(2).toUpper() + t.mid(2, 2) + t.mid(4).toLower());
    }
    if(generate)
        genMessages();
    udpStatus();
}
