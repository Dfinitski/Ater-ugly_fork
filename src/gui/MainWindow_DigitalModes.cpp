// MainWindow_DigitalModes.cpp — digital-mode subsystems: RADE, classic FreeDV
// (FDVU/FDVL) display/meters/Reporter, DAX start/stop and per-slice channels,
// AX.25 / AetherModem with KISS TNC, RTTY decoder routing, WFM software demod
// with NCO-Doppler tracking (DAX IQ, #3407).

#include "MainWindow.h"
#include "DvkAvailabilityGate.h"
#include "DvkPanel.h"
#include "VoiceModeGate.h"
#include "core/ThemeManager.h"
#include "models/VoiceKeyerController.h"
#include "models/VoiceKeyer.h"        // build 1243
#include "models/TransmitModel.h"     // build 1243
#include "core/LocalWavPlayer.h"      // build 1243
#include "core/backends/hl2/Hl2TxLevelPolicy.h"   // build 1247: the MIC gain curve
#include <cmath>

#include <QActionGroup>
#include <QDesktopServices>
#include <QDir>
#include <QSettings>
#include <QStatusBar>
#include <QMenu>
#include <QUrl>
#include "DStarAvailabilityGate.h"
#include "core/AppActivity.h"

#include "AppletPanel.h"
#include "Ax25HfPacketDecodeDialog.h"
#include "PskReporterMapDialog.h"
#include "DaxApplet.h"
#include "PhoneCwApplet.h"
#include "RxApplet.h"
#include "VfoWidget.h"
#include "DaxIqApplet.h"
#include "MainWindowHelpers.h"
#include "PanadapterApplet.h"
#include "PanadapterStack.h"
#include "RttyDecodeSettings.h"
#include "core/DeepRttyEngine.h"   // build 1105
#include "core/RttyTx.h"           // build 1109
#include "core/BundledModels.h"    // build 1116
#include "RttyKeyerPanel.h"        // build 1109
#include "RttyLogDialog.h"         // build 1161
#include "ftx/FtNet.h"             // build 1161: FtLog, QrzLog
#include "ftx/FtUdp.h"             // build 1161
#include "core/ForkBuild.h"        // build 1161: the UDP client's revision
#include "RttyScopeWindow.h"       // build 1141
#include "models/MeterModel.h"     // build 1161: the RTTY QSO's power
#include "models/SliceModel.h"
#include <QDateTime>
#include <QLineEdit>
#include <QTimeZone>
#include <QTimer>
#include <algorithm>
#include <QRegularExpression>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QPointer>
#include <QThread>
#include "models/CwDecodeSettings.h"
#include "SpectrumOverlayMenu.h"
#include "SpectrumWidget.h"
#include "WfmDeviceDialog.h"
#ifdef HAVE_RADE
#include "RadeApplet.h"
#include "core/ForkName.h"
#include "core/RADEEngine.h"
#endif
#include "core/fdv/FdvState.h"
#if defined(Q_OS_MACOS)
#include "core/VirtualAudioBridge.h"
#elif defined(HAVE_PIPEWIRE)
#include "core/PipeWireAudioBridge.h"
#endif
#include "core/AppSettings.h"
#include "core/DigitalVoiceFeature.h"
#include "core/DigitalVoiceWaveformProcess.h"
#include "core/DigitalVoiceWaveformSettings.h"
#include "core/aprs/AprsSettings.h"
#include "core/LogManager.h"
#include "core/WfmDemodulator.h"
#include "core/WfmSettings.h"
#include "models/BandPlanManager.h"
#include "models/RadioModel.h"
#include "models/DaxReceiveModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QMessageBox>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "core/SsbSideband.h"

namespace AetherSDR {

namespace {

// ANAN fork build 310 (operators, 12.11: "FreeDV needs USB or LSB depending
// on the band"). FreeDV follows the analog SSB convention (freedv.org,
// Getting Started: "On bands below 10 MHz, LSB is used for FreeDV. On 10MHz
// and above, USB is used."), so a DV station can be worked on the same
// sideband as voice. 60 m is USB by regulation, as for voice (the whole
// 5.25-5.45 MHz span, which holds every country's 60 m allocation).
QString freeDvSidebandFor(double mhz)
{
    return ssbSidebandFor(mhz);   // build 330: shared with the SSB mode button
}

struct DecoderInputHint {
    QString text;
    QString reason;
};

DecoderInputHint decoderInputHint(DecoderAudioModel::RouteStatus status)
{
    using Status = DecoderAudioModel::RouteStatus;
    if (status == Status::SharedRxAudio) {
        return {QCoreApplication::translate("MainWindow", "RX: shared audio"),
                QCoreApplication::translate("MainWindow",
                    "Decoding the shared receive audio, which mixes every audible slice and "
                    "follows speaker gain and mute. Assign a DAX RX channel (1-8) to the "
                    "selected slice to decode it on its own.")};
    }
    if (status == Status::DaxTransportUnavailable) {
        return {QCoreApplication::translate("MainWindow", "RX: unavailable"),
                QCoreApplication::translate("MainWindow",
                    "No receive audio: the selected slice's DAX transport is unavailable.")};
    }
    return {};
}
} // namespace

void MainWindow::refreshCwInputStatus()
{
    if (m_cwDecoderApplet && m_cwAudio) {
        const DecoderInputHint hint = decoderInputHint(m_cwAudio->routeStatus());
        m_cwDecoderApplet->setCwInputHint(hint.text, hint.reason);
    }
}

void MainWindow::refreshRttyInputStatus()
{
    if (m_rttyDecoderApplet && m_rttyAudio) {
        DecoderInputHint hint = decoderInputHint(m_rttyAudio->routeStatus());
        // Build 1105: which decoder reads the text.
        const QString deep = deepRttyStatusText();
        if (!deep.isEmpty())
            hint.text = hint.text.isEmpty() ? deep : hint.text + QStringLiteral("  ·  ") + deep;
        m_rttyDecoderApplet->setRttyInputHint(hint.text, hint.reason);
    }
}

// ANAN fork build 1105 (operator, 18.12: "which decoder do we have? We need
// the best one, DeepRTTY"). The decoder panel's input line says which decoder
// reads the text.
QString MainWindow::deepRttyStatusText() const
{
    if (!RttyDecodeSettings::deep())
        return tr("Classic decoder");
#ifdef HAVE_ONNX
    if (m_deepRttyEngine && m_deepRttyEngine->isLoaded()) {
        const bool fits = m_rttyDecoderApplet
            && m_rttyDecoderApplet->rttyShiftHz() == DeepRttyEngine::kShiftHz
            && std::abs(m_rttyDecoderApplet->rttyBaud() - DeepRttyEngine::kBaud) < 0.1;
        return fits ? tr("DeepRTTY") : tr("Classic decoder (DeepRTTY: 45.45 Bd / 170 Hz only)");
    }
    return m_deepRttyStatus.isEmpty() ? tr("Classic decoder") : m_deepRttyStatus;
#else
    return tr("Classic decoder (built without ONNX Runtime)");
#endif
}

// ANAN fork build 1109 (operator, 18.12: "RTTY transmit -- go by MMTTY; the
// macros as the CW ones for now"). One keyboard (RttyKeyerPanel), moved to
// the RTTY pane the decoder writes to (routeRttyDecoderOutput); its waveform
// is RttyTx's, taken by the transmit thread while the transmitting receiver
// is in RTTY (Hl2Backend::pushTxPassband arms it).
RttyKeyerPanel* MainWindow::ensureRttyKeyer()
{
    if (auto* k = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data()))
        return k;
    auto* keyer = new RttyKeyerPanel;
    m_rttyKeyer = keyer;
    keyer->attachShortcuts(this);
    connect(keyer, &RttyKeyerPanel::txRequested, this, [this](bool on) { rttyKeyerPtt(on); });
    connect(keyer, &RttyKeyerPanel::scopeRequested, this, [this] { showRttyScope(); });   // build 1141
    connect(keyer, &RttyKeyerPanel::logRequested, this, [this] { rttyLogQso(); });         // build 1161
    // Build 1161: the forward power while the keyboard transmits (the QSO's
    // power in the log, as the FTX window's notePower); a new Call starts again.
    connect(&m_radioModel.meterModel(), &MeterModel::txMetersChanged, keyer, [this](float fwdW, float, bool) {
        const SliceModel* tx = m_radioModel.txSlice();
        if (fwdW > 0.0f && tx && tx->mode() == QLatin1String("RTTY")
            && (m_rttyKeyerTx || m_radioModel.transmitModel().isMox()))
            m_rttyQsoPowerW = std::max(m_rttyQsoPowerW, static_cast<double>(fwdW));
    });
    connect(keyer->findChild<QLineEdit*>(QStringLiteral("rttyKeyerCall")), &QLineEdit::textChanged, this,
            [this](const QString&) { m_rttyQsoPowerW = 0.0; });
    TransmitModel& tm = m_radioModel.transmitModel();
    const auto follow = [this] {
        TransmitModel& model = m_radioModel.transmitModel();
        // Build 1137: the radio's published transmit edge too -- it has a
        // signal and drops with the unkey (as the FTX waterfall, build 1060).
        const bool on = model.isMox() || model.isTransmitting() || m_radioModel.isRadioTransmitting();
        if (!on)
            m_rttyKeyerTx = false;
        if (auto* k = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data()))
            k->setTransmitting(on);
    };
    connect(&tm, &TransmitModel::moxChanged, keyer, [follow](bool) { follow(); });
    connect(&tm, &TransmitModel::transmittingChanged, keyer, [follow](bool) { follow(); });
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged, keyer, [follow](bool) { follow(); });   // build 1137
    // Build 1138 (the user's log, 20.12: after an over that ended at the RX
    // point no later macro keyed -- no MOX ON at all, no refusal): the unkey
    // signals come while TransmitModel::isMox() still holds the over's true
    // (the backend's state, set later WITHOUT a signal), so this saw "on" at
    // its last call and the keyboard kept m_transmitting -- runMacro() then
    // never asks for the key. Looked at again four times a second.
    {
        auto* poll = new QTimer(keyer);
        poll->setInterval(250);
        connect(poll, &QTimer::timeout, keyer, [follow] { follow(); });
        poll->start();
    }
    // Build 1112: OUR ERROR (1109) -- this ran updateKeyerAvailability(),
    // and the first call comes while the main window is still being built
    // (the first panadapter routes the RTTY decoder before the status-bar
    // indicators exist): m_cwxIndicator->setEnabled() on null, a crash at
    // start (access violation reading 0x8 in Qt6Widgets). Only this
    // keyboard's own shortcuts are set here; updateKeyerAvailability() keeps
    // them right from then on.
    {
        const SliceModel* tx = m_radioModel.txSlice();
        keyer->setShortcutsEnabled(tx && tx->mode() == QLatin1String("RTTY") && m_radioModel.isConnected());
    }
    return keyer;
}

void MainWindow::showRttyScope()
{
    // Build 1141: one window, made on the first request (a tool window of the
    // main window: no parentless widget at the start), shown and raised.
    if (!m_rttyScope)
        m_rttyScope = new RttyScopeWindow(&m_rttyDecoder, this);
    m_rttyScope->show();
    m_rttyScope->raise();
    m_rttyScope->activateWindow();
}

// Build 1161 (a user: "RTTY works properly, but you have to enter the
// entries into the log manually"): the Log button -- the QSO with the Call,
// filled in (599 / 599, the start = when the Call was set, the end = now, the
// transmitting receiver's frequency, the overs' power, my call and locator of
// the FTX window) and editable; then, as an FT8 QSO of the FTX window: the
// ADIF log (~/AetherSDR-FTX/wsjtx_log.adi), the logger by WSJT-X UDP (QSO
// Logged + Logged ADIF, the FTX window's server, when on) and QRZ.com (its
// API key; the QSOs of the log not sent yet, as its QRZ button).
void MainWindow::rttyLogQso()
{
    auto* keyer = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data());
    if (!keyer)
        return;
    const QSettings ftx(QDir::homePath() + QStringLiteral("/AetherSDR-FTX/Options.ini"), QSettings::IniFormat);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    FtLog::Qso q;
    q.call = keyer->call();
    q.rstSent = QStringLiteral("599");
    q.rstRcvd = QStringLiteral("599");
    q.mode = QStringLiteral("RTTY");
    q.offMs = now;
    const qint64 since = keyer->callSetMs();
    q.onMs = (since > 0 && now - since < 3600 * 1000) ? since : now;
    if (const SliceModel* tx = m_radioModel.txSlice())
        q.freqHz = qRound64(tx->frequency() * 1e6);
    q.powerW = m_rttyQsoPowerW;
    q.myCall = ftx.value(QStringLiteral("FT/MyCall")).toString().trimmed().toUpper();
    QString g = ftx.value(QStringLiteral("FT/MyGrid")).toString().trimmed();
    if (g.size() >= 4)
        g = g.left(2).toUpper() + g.mid(2, 2) + g.mid(4).toLower();
    q.myGrid = g;

    RttyLogDialog dlg(q, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    q = dlg.qso();
    if (q.call.isEmpty())
        return;
    QString why;
    if (!FtLog::append(q, &why)) {
        statusBar()->showMessage(QStringLiteral("RTTY log: ") + why, 8000);
        qWarning().noquote() << "RTTY log:" << why;
        return;
    }
    qInfo().noquote() << "RTTY: logged" << FtLog::record(q);
    QString done = QStringLiteral("RTTY QSO with %1 logged (%2)").arg(q.call, FtLog::path());

    // The logger: the FTX window's WSJT-X UDP server (its client id of its
    // own: the FTX window's may be running too), told and then closed.
    if (ftx.value(QStringLiteral("FT/UdpOn"), true).toBool()) {
        if (!m_rttyUdp)
            m_rttyUdp = new FtUdp(QStringLiteral("AetherSDR RTTY"), QCoreApplication::applicationVersion(),
                                  QStringLiteral("build %1").arg(AETHER_FORK_BUILD), this);
        QString host = ftx.value(QStringLiteral("FT/UdpHost"), QStringLiteral("127.0.0.1")).toString().trimmed();
        if (host.isEmpty())
            host = QStringLiteral("127.0.0.1");
        m_rttyUdp->setServer(host, quint16(ftx.value(QStringLiteral("FT/UdpPort"), 2237).toInt()));
        if (m_rttyUdp->isOn()) {
            const QDateTime off = QDateTime::fromMSecsSinceEpoch(q.offMs, QTimeZone::UTC);
            const QDateTime on = QDateTime::fromMSecsSinceEpoch(q.onMs, QTimeZone::UTC);
            m_rttyUdp->qsoLogged(off, q.call, q.grid, quint64(std::max<qint64>(0, q.freqHz)), q.mode,
                                 q.rstSent, q.rstRcvd,
                                 q.powerW > 0 ? QString::number(q.powerW, 'f', 0) : QString(),
                                 q.comment, q.name, on, QString(), q.myCall, q.myGrid,
                                 QString(), QString(), QString());
            m_rttyUdp->loggedAdif(FtLog::record(q).toUtf8());
            done += QStringLiteral(", to the logger at ") + m_rttyUdp->serverText();
            FtUdp* udp = m_rttyUdp;
            QTimer::singleShot(3000, udp, [udp] {
                udp->closeDown();
                udp->setServer(QString(), 0);
            });
        }
    }

    // QRZ.com: the QSOs of the log not sent yet (this one among them).
    const QString key = ftx.value(QStringLiteral("FT/QrzApiKey")).toString().trimmed();
    if (!key.isEmpty()) {
        if (!m_rttyQrz) {
            m_rttyQrz = new QrzLog(this);
            connect(m_rttyQrz, &QrzLog::finished, this, [this](int ok, int failed) {
                statusBar()->showMessage(QStringLiteral("QRZ.com: %1 QSO(s) sent, %2 failed").arg(ok).arg(failed), 8000);
            });
        }
        if (!m_rttyQrz->busy()) {
            m_rttyQrz->upload(key);
            done += QStringLiteral(", sending to QRZ.com");
        }
    }
    statusBar()->showMessage(done, 8000);
    m_rttyQsoPowerW = 0.0;
}

void MainWindow::rttyKeyerSetCall(const QString& callsign)
{
    // The call alone: a spot's text may carry more ("K1ABC/P de ...").
    QString call = callsign.trimmed().toUpper();
    const int sp = call.indexOf(QLatin1Char(' '));
    if (sp > 0)
        call = call.left(sp);
    if (call.isEmpty())
        return;
    if (auto* k = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data()))
        k->setCall(call);
}

void MainWindow::syncRttyTxParams()
{
    if (!m_rttyDecoderApplet)
        return;
    RttyTx::instance().setParams(static_cast<double>(m_rttyDecoderApplet->rttyBaud()),
                                 m_rttyDecoderApplet->rttyShiftHz(),
                                 m_rttyDecoderApplet->rttyReverse());
}

void MainWindow::rttyKeyerPtt(bool on)
{
    TransmitModel& tm = m_radioModel.transmitModel();
    if (!on) {
        // Build 1137: the radio's transmit edge counts too (see follow above).
        const bool keyed = tm.isMox() || tm.isTransmitting() || m_radioModel.isRadioTransmitting();
        qInfo() << "MainWindow: RTTY keyer unkey -- mox" << tm.isMox() << "transmitting" << tm.isTransmitting()
                << "radio TX" << m_radioModel.isRadioTransmitting() << "keyer's own" << m_rttyKeyerTx;
        if (keyed || m_rttyKeyerTx)
            m_radioModel.setTransmit(false, TransmitModel::PttSource::Dax);
        m_rttyKeyerTx = false;
        return;
    }
    const bool modelOn = tm.isMox() || tm.isTransmitting();
    if (m_radioModel.isRadioTransmitting() || (modelOn && m_rttyKeyerTx)) {
        // On the air already: the buffer goes out with it. Build 1137: past
        // an RX point too (the generator was holding mark).
        qInfo() << "MainWindow: RTTY keyer: on the air already -- the text goes out in this over"
                << (RttyTx::instance().holding() ? "(after the RX point)" : "");
        RttyTx::instance().resume();
        return;
    }
    if (modelOn) {
        // Build 1137: the model still says "on" while the radio does not
        // transmit and the keyer did not key: a state left from the last
        // over (set without a signal) -- released first, or the key below
        // would change nothing.
        qInfo() << "MainWindow: RTTY keyer: the transmit model still on (mox" << tm.isMox()
                << "transmitting" << tm.isTransmitting() << ") with no radio TX -- released first";
        m_radioModel.setTransmit(false, TransmitModel::PttSource::Dax);
    }
    qInfo() << "MainWindow: RTTY keyer key";
    QString why;
    const SliceModel* tx = m_radioModel.txSlice();
    if (!m_radioModel.isConnected())
        why = tr("no radio");
    else if (!tx || tx->mode() != QLatin1String("RTTY"))
        why = tr("the transmitting receiver is not in RTTY");
    if (!why.isEmpty()) {
        statusBar()->showMessage(tr("RTTY transmit refused: %1").arg(why), 5000);
        return;
    }
    syncRttyTxParams();
    m_rttyKeyerTx = true;
    // As the FTX mode keys (build 394): generated audio, not a voice MOX.
    m_radioModel.setTransmit(true, TransmitModel::PttSource::Dax);
    QTimer::singleShot(400, this, [this] {
        TransmitModel& model = m_radioModel.transmitModel();
        if (!m_rttyKeyerTx || model.isMox() || model.isTransmitting() || m_radioModel.isRadioTransmitting())
            return;   // (build 1137: the radio's transmit edge counts too)
        m_rttyKeyerTx = false;
        qInfo() << "MainWindow: RTTY transmit refused by the transmitter";
        statusBar()->showMessage(tr("RTTY transmit refused (the band, the transmit limits, an interlock?)"), 5000);
    });
}

// Build 1106 (operator, 18.12: "like CW, download nothing, ship it in the
// release"): the DeepRTTY model ships next to the executable as
// models/deeprtty/model.onnx (copied there by the build). It is checked by
// size and SHA-256 and loaded on a worker thread, then handed to the decoder.
void MainWindow::ensureDeepRtty()
{
    const bool wanted = RttyDecodeSettings::deep();
    m_rttyDecoder.setDeepWanted(wanted);
    m_rttyDecoder.setDeepHopMs(RttyDecodeSettings::deepHopMs());   // build 1142
#ifdef HAVE_ONNX
    if (!wanted || m_deepRttyEngine || m_deepRttyLoading || m_deepRttyGaveUp) {
        refreshRttyInputStatus();
        return;
    }
    m_deepRttyLoading = true;
    m_deepRttyStatus = tr("DeepRTTY: loading…");
    refreshRttyInputStatus();
    // Build 1116: found on every system (BundledModels.h: next to the
    // program, in the macOS bundle's Resources, in share/aethersdr).
    const QString found = BundledModels::find(QStringLiteral("deeprtty"), QStringLiteral("model.onnx"));
    const QString path = (found.isEmpty() ? QCoreApplication::applicationDirPath() + QStringLiteral("/models/deeprtty")
                                          : found) + QStringLiteral("/model.onnx");
    QPointer<MainWindow> self(this);
    QThread* loader = QThread::create([self, path]() {
        QString problem;
        {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                problem = QStringLiteral("not found");
            } else if (file.size() != 14035612) {
                problem = QStringLiteral("wrong size");
            } else {
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if (!hash.addData(&file) || hash.result().toHex()
                        != QByteArrayLiteral("84b80f2cdea5b8bc21564ab2aa42839ee81d25b614a98309d9bef0ef1230bfa7"))
                    problem = QStringLiteral("damaged (SHA-256 mismatch)");
            }
        }
        std::shared_ptr<DeepRttyEngine> engine;
        if (problem.isEmpty()) {
            engine = std::make_shared<DeepRttyEngine>();
            if (!engine->loadModel(path.toStdString()))
                problem = QStringLiteral("failed to load");
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, engine, problem, path]() {
            if (!self)
                return;
            self->m_deepRttyLoading = false;
            if (problem.isEmpty()) {
                self->m_deepRttyEngine = engine;
                self->m_rttyDecoder.setDeepEngine(engine);
                self->m_deepRttyStatus.clear();
                qCInfo(lcDsp) << "DeepRTTY: model loaded from" << path;
            } else {
                self->m_deepRttyGaveUp = true;   // classic until restart
                self->m_deepRttyStatus = MainWindow::tr("Classic decoder (DeepRTTY model %1)").arg(problem);
                qCWarning(lcDsp) << "DeepRTTY: model" << problem << path;
            }
            self->refreshRttyInputStatus();
        }, Qt::QueuedConnection);
    });
    connect(loader, &QThread::finished, loader, &QObject::deleteLater);
    loader->start();
#else
    refreshRttyInputStatus();
#endif
}

void MainWindow::stopCwRx()
{
    if (m_cwAudio) { m_cwAudio->setEnabled(false); }
    m_cwDecoder.stop();
}


#ifdef HAVE_CW_RX_BACKENDS
void MainWindow::selectCwRxBackend(const QString& backend)
{
    if (!m_cwDecoder.selectBackend(backend)) { return; }
    m_cwCallsignSpotter.clear();
    CwDecodeSettings::setBackend(backend);
    if (m_cwDecoderApplet && m_cwDecoder.supportsTuning()) {
        m_cwDecoder.setPitchRange(m_cwDecoderApplet->pitchRangeLow(), m_cwDecoderApplet->pitchRangeHigh());
        m_cwDecoder.setSpeedRange(m_cwDecoderApplet->speedRangeLow(), m_cwDecoderApplet->speedRangeHigh());
    }
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            for (VfoWidget* vfo : applet->findChildren<VfoWidget*>()) {
                vfo->refreshCwDecoderControls();
            }
        }
    }
    if (m_cwDecoderApplet) {
        m_cwDecoderApplet->clearCwText();
        m_cwDecoderApplet->setCwStats(0, 0);
    }
    refreshCwDecodeState();
}
void MainWindow::refreshCwRxStatus()
{
    // Every pan builds its own engine combo and tuning controls, so stating
    // only the targeted applet leaves the others advertising the wrong backend
    // and, worse, leaves a previously-targeted pan's controls disabled for good.
    // Same broadcast selectCwRxBackend() already does for the Zero Beat button.
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            applet->setCwBackendState(m_cwDecoder.backendKey(), m_cwDecoder.supportsTuning(),
                m_cwDecoder.status(), m_cwDecoder.preparing(), m_cwDecoder.canRetry(),
                m_cwDecoder.detail());
        }
    } else if (m_cwDecoderApplet) {
        m_cwDecoderApplet->setCwBackendState(m_cwDecoder.backendKey(), m_cwDecoder.supportsTuning(),
            m_cwDecoder.status(), m_cwDecoder.preparing(), m_cwDecoder.canRetry(), m_cwDecoder.detail());
    }
}
void MainWindow::cwRxModelAction()
{
    if (m_cwDecoder.preparing()) { m_cwDecoder.cancelPreparation(); }
    else { m_cwDecoder.retry(); }
}
void MainWindow::appendUnscoredCwText(const QString& text)
{
    if (m_cwDecoderApplet && m_cwDecoder.isRunning()) {
        m_cwDecoderApplet->appendUnscoredCwText(text);
    }
}
void MainWindow::appendColoredCwText(const QString& text, float cost)
{
    if (m_cwDecoderApplet && m_cwDecoder.isRunning()) {
        m_cwDecoderApplet->appendColoredCwText(text, cost);
    }
}
void MainWindow::refreshCwRxBackend()
{
    m_cwDecoder.selectBackend(CwDecodeSettings::backend());
    connect(&m_cwDecoder, &CwRxModel::unscoredTextDecoded,
        this, &MainWindow::appendUnscoredCwText, Qt::UniqueConnection);
    connect(&m_cwDecoder, &CwRxModel::coloredTextDecoded,
        this, &MainWindow::appendColoredCwText, Qt::UniqueConnection);
    connect(&m_cwDecoder, &CwRxModel::statusChanged,
        this, &MainWindow::refreshCwRxStatus, Qt::UniqueConnection);
    if (m_cwDecoderApplet) {
        connect(m_cwDecoderApplet, &PanadapterApplet::cwEngineChanged,
            this, &MainWindow::selectCwRxBackend, Qt::UniqueConnection);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwModelActionRequested,
            this, &MainWindow::cwRxModelAction, Qt::UniqueConnection);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
            this, &MainWindow::stopCwRx, Qt::UniqueConnection);
    }
    refreshCwRxStatus();
}
#endif

void MainWindow::scheduleDigitalVoiceAutoStart()
{
    if (!kLocalDigitalVoiceWaveformAvailable
        || !DigitalVoiceWaveformSettings::autoStart()
        || !m_radioModel.backendCapabilities().hasWaveforms) {
        return;
    }

    QTimer::singleShot(3000, this, [this] {
        // The helper must reach the radio directly; a SmartLink/WAN session's
        // advertised LAN address is not a usable transport endpoint.
        // hasWaveforms is the same gate as Tools ▸ Waveforms… and the
        // AetherModem D-STAR tab: without a SmartSDR waveform API the
        // helper cannot register and would run with no reachable Stop.
        if (!dstarServiceCanStart(m_radioModel.isConnected(), m_radioModel.isWan(),
                                  m_radioModel.backendCapabilities().hasWaveforms)) {
            return;
        }
        m_radioModel.dstarModel().start(
            m_radioModel.radioAddress(), m_radioModel.callsign());
    });
}

void MainWindow::stopDigitalVoiceService(bool waitForExit)
{
    if (waitForExit) {
        DigitalVoiceWaveformProcess::instance().stopAndWait();
    } else {
        DigitalVoiceWaveformProcess::instance().stop();
    }
}

void MainWindow::showAx25HfPacketDecodeDialog()
{
    SliceModel* slice = activeSlice();

    // Construct on first open if it didn't already come up via
    // startKissTncOnStartupIfConfigured(). Intentionally NOT using
    // showOrRaisePersistent() here because that template sets
    // WA_DeleteOnClose: closing the window would destroy the dialog and
    // along with it the KISS TCP server, dropping every connected client
    // without warning. The TNC server lifecycle is decoupled from the
    // window's open/close cycle — the dialog stays alive as long as
    // MainWindow does and is just hidden on close.
    if (!m_ax25HfPacketDecodeDialog) {
        auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, slice, this);
        m_ax25HfPacketDecodeDialog = dlg;
    }
    m_ax25HfPacketDecodeDialog->setAttachedSlice(slice);
#ifdef HAVE_MQTT
    m_ax25HfPacketDecodeDialog->setMqttClient(m_mqttClient);
#endif
    m_ax25HfPacketDecodeDialog->show();
    m_ax25HfPacketDecodeDialog->raise();
    m_ax25HfPacketDecodeDialog->activateWindow();
}

void MainWindow::startKissTncOnStartupIfConfigured()
{
    if (m_ax25HfPacketDecodeDialog)
        return; // already constructed (e.g. user opened the window)
    // One-shot migration from legacy flat keys (AetherModemKissTnc*) into
    // the nested-JSON blob (Constitution Principle V). Safe to call on
    // every startup — no-op once the blob exists.
    TncSettings::migrateLegacy();
    // Two launch-time services live in the AetherModem dialog: the KISS TCP
    // server and the APRS modem autostart. Either one warrants constructing
    // the dialog now.
    if (!TncSettings::startOnStartup() && !AprsSettings::modemAutostart())
        return;

    // Construct the AetherModem window hidden and persistent (no WA_DeleteOnClose)
    // so the KISS TCP server / APRS modem runs from launch and survives the
    // window being closed. The dialog's constructor auto-starts the TNC and
    // the modem per their respective settings.
    auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, activeSlice(), this);
    m_ax25HfPacketDecodeDialog = dlg;
#ifdef HAVE_MQTT
    m_ax25HfPacketDecodeDialog->setMqttClient(m_mqttClient);
#endif
}

Ax25HfPacketDecodeDialog* MainWindow::ensureAx25HfPacketDecodeDialog()
{
    if (m_ax25HfPacketDecodeDialog)
        return m_ax25HfPacketDecodeDialog.data();

    // Construct hidden and persistent, exactly as
    // startKissTncOnStartupIfConfigured() does. The automation bridge must be
    // able to drive the modem on a headless soak box where nobody ever opened
    // the window; the dialog is a service host, not just a view.
    TncSettings::migrateLegacy();
    auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, activeSlice(), this);
    m_ax25HfPacketDecodeDialog = dlg;
#ifdef HAVE_MQTT
    dlg->setMqttClient(m_mqttClient);
#endif
    return dlg;
}

QJsonObject MainWindow::automationModemCommand(const QString& verb,
                                               const QString& action,
                                               const QString& value,
                                               const std::shared_ptr<TxController>& controller,
                                               const TxController::Input& input)
{
    Ax25HfPacketDecodeDialog* dlg = ensureAx25HfPacketDecodeDialog();
    if (!dlg) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("could not construct the AetherModem window")}};
    }
    return dlg->automationCommand(verb, action, value, controller, input);
}

// External-controller methods (FlexControl, HID encoders / RC-28 / TMate 2 /
// Ulanzi / PowerMate / Shuttle, StreamDeck labels, control-devices snapshot)
// live in MainWindow_Controllers.cpp (#3351 Phase 1a).


void MainWindow::routeRttyDecoderOutput()
{
    PanadapterApplet* target = nullptr;
    if (auto* s = activeSlice(); s && m_panStack && !s->panId().isEmpty())
        target = m_panStack->panadapter(s->panId());
    if (!target) target = m_panApplet;

    if (target == m_rttyDecoderApplet) return;

    if (m_rttyDecoderApplet) {
        // Keep the old pan from retaining a visible RTTY dock when startup
        // status ordering or a slice switch moves decoder ownership (#4409).
        m_rttyDecoderApplet->setRttyPanelVisible(false);
        disconnect(&m_rttyDecoder, &RttyDecoder::textDecoded,
                   m_rttyDecoderApplet, &PanadapterApplet::appendRttyText);
        disconnect(&m_rttyDecoder, &RttyDecoder::statsUpdated,
                   m_rttyDecoderApplet, &PanadapterApplet::setRttyStats);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyMarkHzChanged,
                   &m_rttyDecoder, &RttyDecoder::setMarkFreqHz);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyShiftHzChanged,
                   &m_rttyDecoder, &RttyDecoder::setShiftHz);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyBaudChanged,
                   &m_rttyDecoder, &RttyDecoder::setBaudRate);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyReverseChanged,
                   &m_rttyDecoder, &RttyDecoder::setReversePolarity);
    }
    for (const QMetaObject::Connection& c : std::as_const(m_rttyAppletConns))
        disconnect(c);
    m_rttyAppletConns.clear();
    if (m_rttyDecoderApplet)
        m_rttyDecoderApplet->setRttyKeyer(nullptr);   // build 1109

    m_rttyDecoderApplet = target;

    if (m_rttyDecoderApplet) {
        connect(&m_rttyDecoder, &RttyDecoder::textDecoded,
                m_rttyDecoderApplet, &PanadapterApplet::appendRttyText);
        connect(&m_rttyDecoder, &RttyDecoder::statsUpdated,
                m_rttyDecoderApplet, &PanadapterApplet::setRttyStats);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyMarkHzChanged,
                &m_rttyDecoder, &RttyDecoder::setMarkFreqHz);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyShiftHzChanged,
                &m_rttyDecoder, &RttyDecoder::setShiftHz);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyBaudChanged,
                &m_rttyDecoder, &RttyDecoder::setBaudRate);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyReverseChanged,
                &m_rttyDecoder, &RttyDecoder::setReversePolarity);
        // Build 1105: the input line says whether DeepRTTY applies.
        PanadapterApplet* applet = m_rttyDecoderApplet;
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyBaudChanged, this,
                [this, applet](float) { if (m_rttyDecoderApplet == applet) refreshRttyInputStatus(); }));
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyShiftHzChanged, this,
                [this, applet](int) { if (m_rttyDecoderApplet == applet) refreshRttyInputStatus(); }));
        // Build 1106: the panel's decoder selector.
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyEngineChanged, this,
                [this, applet](bool) { if (m_rttyDecoderApplet == applet) ensureDeepRtty(); }));
        // Build 1109: the RTTY keyboard under this pane's text; the pane's
        // speed / shift / REV are the transmitter's too; a call double-clicked
        // in the received text goes to the keyboard's Call field.
        applet->setRttyKeyer(ensureRttyKeyer());
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyBaudChanged, this,
                [this, applet](float) { if (m_rttyDecoderApplet == applet) syncRttyTxParams(); }));
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyShiftHzChanged, this,
                [this, applet](int) { if (m_rttyDecoderApplet == applet) syncRttyTxParams(); }));
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyReverseChanged, this,
                [this, applet](bool) { if (m_rttyDecoderApplet == applet) syncRttyTxParams(); }));
        m_rttyAppletConns.append(connect(applet, &PanadapterApplet::rttyWordPicked, this,
                [this, applet](const QString& word) {
                    static const QRegularExpression kCall(
                        QStringLiteral("^([A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z0-9]{0,4}(/[A-Z0-9]{1,4})?$"));
                    auto* keyer = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data());
                    if (m_rttyDecoderApplet == applet && keyer && kCall.match(word).hasMatch()
                        && word.contains(QRegularExpression(QStringLiteral("[A-Z]"))))
                        keyer->setCall(word);
                }));
        syncRttyTxParams();
    }
    refreshRttyInputStatus();
}

void MainWindow::onRttyPanelCloseRequested()
{
    // The ✕ on the RTTY pane is the operator saying "I don't want this
    // window", not "hide it until something touches the slice" (#5353).
    // Record it before refreshing, or the very next refresh — a slice
    // switch, an active-pan change, or the rtty_mark echo the radio sends
    // on a band change — would recompute visibility from the mode alone
    // and put the pane straight back up.
    RttyDecodeSettings::setEnabled(false);
    refreshRttyDecodeState();
}

void MainWindow::refreshRttyDecodeState()
{
    auto* s = activeSlice();
    // Auto-activate only for RTTY mode; DIGL carries PSK31, FT8, SSTV etc.
    // Mode makes the decoder available; the persisted enable flag (default
    // True) records whether the operator wants it (#5353).
    const bool isRtty = s && s->mode() == "RTTY";
    const bool wanted = isRtty && RttyDecodeSettings::enabled();

    if (m_rttyAudio) {
        m_rttyAudio->setSlice(s);
        m_rttyAudio->setEnabled(wanted && m_rttyDecoderApplet);
    }

    setDecoderPanelVisibleOnly(m_rttyDecoderApplet, wanted,
                               &PanadapterApplet::setRttyPanelVisible);

    if (!wanted) {
        if (m_rttyDecoder.isRunning()) m_rttyDecoder.stop();
        return;
    }

    // Can't push params or start without the applet — the panel combos
    // hold the user's choices and we have no fallback source for them.
    if (!m_rttyDecoderApplet) return;

    const int markHz = m_rttyDecoderApplet->rttyMarkHz();
    // markHz == 0 means "Auto": follow the radio's rttyMark setting
    const int effectiveMark = (markHz > 0) ? markHz : s->rttyMark();
    m_rttyDecoder.setMarkFreqHz(effectiveMark);
    m_rttyDecoder.setShiftHz(m_rttyDecoderApplet->rttyShiftHz());
    m_rttyDecoder.setBaudRate(m_rttyDecoderApplet->rttyBaud());
    m_rttyDecoder.setReversePolarity(m_rttyDecoderApplet->rttyReverse());

    if (!m_rttyDecoder.isRunning()) m_rttyDecoder.start();
    ensureDeepRtty();   // build 1105
    syncRttyTxParams();   // build 1109
}


#ifdef HAVE_RADE
void MainWindow::activateRADE(int sliceId)
{
    // Guard against duplicate activation (VfoWidget + RxApplet both selecting RADE)
    if (m_radeSliceId == sliceId && m_radeEngine && m_radeEngine->isActive())
        return;

    // If RADE is already active on a different slice, deactivate it first
    if (m_radeSliceId >= 0 && m_radeSliceId != sliceId)
        deactivateRADE();

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    // RADE receives DAX channel audio (PanadapterStream::daxPcmReady), and only
    // a Flex backend has a PanadapterStream. Decline before anything below
    // mutates station state (TX badge, PTT-off hook, setRadeMode(), mic
    // capture), which would otherwise leave a half-RADE radio. Mirrors
    // startDax()'s guard.
    if (!m_radioModel.panStream()) {
        // ANAN-100D port: no DAX here -- FDV runs locally in the backend.
        activateLocalFdv(sliceId);
        return;
    }
    if (!m_radioModel.panStream()) {
        qCWarning(lcRade) << "MainWindow: RADE needs DAX audio, which this radio"
                          << "does not provide — refusing to activate on slice"
                          << sliceId;
        // Un-stick the control that asked. RADE is selected by a TOGGLE
        // (RxApplet/VfoWidget::radeActivated), not by the slice mode — it runs
        // on an ordinary DIGU/DIGL slice — so the slice's mode is the
        // operator's choice and is deliberately left alone. What must be reset
        // is the toggle, which has already drawn itself active; the same three
        // setters deactivateRADE() uses, so a decline and a teardown leave the
        // UI in the identical state.
        if (auto* sw = spectrumForSlice(s)) {
            if (auto* vfo = sw->vfoWidget(sliceId))
                vfo->setRadeActive(false);
        }
        if (m_appletPanel) {
            m_appletPanel->phoneCwApplet()->setRadeActive(false);
            if (auto* applet = m_appletPanel->radeApplet())
                applet->setRadeActive(false);
        }
        QMessageBox::warning(this, tr("RADE Unavailable"),
            tr("RADE needs DAX audio, which this radio does not provide.\n\n"
               "RADE's modem receives on a DAX channel, and only a FlexRadio "
               "offers one."));
        return;
    }

    // Capture TX slice owner before potentially moving the badge, so the
    // failure path can restore it.  -1 means no TX slice existed.
    int prevTxSliceId = sliceId;
    if (!s->isTxSlice()) {
        prevTxSliceId = -1;
        for (auto* sl : m_radioModel.slices()) {
            if (sl && sl->isTxSlice()) { prevTxSliceId = sl->sliceId(); break; }
        }
    }

    // RADE needs to be the TX slice so it can transmit modem audio.
    // Move TX badge to the RADE slice automatically.
    if (!s->isTxSlice())
        s->setTxSlice(true);

    // Set radio mode to DIGU/DIGL (passthrough for OFDM modem).
    // Use band convention from BandDefs to pick sideband — 60m is USB
    // despite being below 10 MHz (#875).
    double freqMhz = s->frequency();
    QString mode = "DIGU";
    for (const auto& band : AetherSDR::kBands) {
        if (freqMhz >= band.lowMhz && freqMhz <= band.highMhz) {
            mode = (QString(band.defaultMode) == "LSB") ? "DIGL" : "DIGU";
            break;
        }
    }
    const QString prevMode       = s->mode();
    const int     prevFilterLow  = s->filterLow();
    const int     prevFilterHigh = s->filterHigh();
    s->setMode(mode);
    if (mode == "DIGL")
        s->setFilterWidth(-2250, -750);
    else
        s->setFilterWidth(750, 2250);

    // Remember which slice and its previous mute state
    m_radeSliceId = sliceId;
    m_radePrevMute = s->audioMute();
    s->setAudioMute(true);

    // Auto-deactivate if the slice mode is changed externally (TCI, profile
    // load, remote SmartSDR client) — those paths bypass the VfoWidget and
    // RxApplet combos and would otherwise leave audio_mute=1 stranded.
    connect(s, &SliceModel::modeChanged,
            this, &MainWindow::onRadeSliceModeChanged,
            Qt::UniqueConnection);

    // Create RADE engine on a worker thread for multi-core utilization
    if (!m_radeEngine) {
        m_radeEngine = new RADEEngine;  // no parent — will be moved to worker thread
        m_radeThread = new QThread(this);
        m_radeThread->setObjectName("RADEEngine");
        m_radeEngine->moveToThread(m_radeThread);
        connect(m_radeThread, &QThread::finished, m_radeEngine, &QObject::deleteLater);
        AetherSDR::startStreamThread(m_radeThread);   // High QoS; see AppActivity.h
    }
    // start() must be invoked on the worker thread
    bool ok = false;
    QMetaObject::invokeMethod(m_radeEngine, [this, &ok]() {
        ok = m_radeEngine->start();
    }, Qt::BlockingQueuedConnection);
    if (!ok) {
        qCWarning(lcRade) << "MainWindow: RADE engine failed to start — restoring slice state";
        deactivateRADE();
        if (auto* sl = m_radioModel.slice(sliceId)) {
            sl->setMode(prevMode);
            sl->setFilterWidth(prevFilterLow, prevFilterHigh);
            if (prevTxSliceId != sliceId) {
                if (prevTxSliceId >= 0) {
                    if (auto* prevTx = m_radioModel.slice(prevTxSliceId)) {
                        prevTx->setTxSlice(true);
                    }
                } else {
                    sl->setTxSlice(false);
                }
            }
        }
        return;
    }
    m_radioModel.setDigitalVoiceTxSlice(sliceId);

    // Encode the operator callsign into the EOO frame so the far end can decode it.
    // Resolution order mirrors startFreeDvReporting: radio-stored callsign if
    // "Use radio" is set and non-empty, otherwise the user's saved FreeDV callsign.
    {
        auto& cs = AppSettings::instance();
        QString callsign;
        if (cs.value("FreeDvUseRadioCallsign", "True").toString() == "True"
                && !m_radioModel.callsign().isEmpty()) {
            callsign = m_radioModel.callsign();
        } else {
            callsign = cs.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
        }
        if (!callsign.isEmpty()) {
            QMetaObject::invokeMethod(m_radeEngine, [this, callsign]() {
                m_radeEngine->setTxCallsign(callsign);
            }, Qt::QueuedConnection);
        } else {
            qCWarning(lcRade) << "MainWindow: RADE TX EOO callsign not set — configure callsign in SpotHub FreeDV tab";
        }
    }

    // RADE sends VITA-49 modem audio directly (like TCI), so it needs its own
    // dax_tx stream regardless of platform.  On Windows the ExternalDaxRouteOnly
    // path used by updateDaxTxMode() is intentionally blocked by policy (SmartSDR
    // DAX2 owns the audio-device layer), but that policy doesn't apply here —
    // RADE never touches Windows audio devices.  RadeModemTx is always allowed.
    m_radioModel.ensureDaxTxStream(DaxTxRequestReason::RadeModemTx);

    // Only route mic→RADE when the RADE slice IS the TX slice.
    // If another slice is TX (e.g. USB voice), leave its audio path alone.
    m_audio->setRadeMode(s->isTxSlice());
    syncRadeTransmitDax(s->isTxSlice());

    // TX path: mic -> RADEEngine (worker) -> sendModemTxAudio (main)
    connect(m_audio, &AudioEngine::txRawPcmReady,
            m_radeEngine, &RADEEngine::feedTxAudio, Qt::QueuedConnection);
    connect(m_radeEngine, &RADEEngine::txModemReady,
            m_audio, &AudioEngine::sendModemTxAudio, Qt::QueuedConnection);

    // Phase 3: PTT Orchestration — three-layer intercept to hold TX open until
    // the EOO frame has fully played out on the radio before set_mox=0 is sent.
    //
    // Layer 1 — PttOffHook: catches MOX button (TxApplet) and TciServer callers
    // that go through TransmitModel::requestPttOff(). Fires BEFORE setMox(false),
    // so the radio stays in TX while EOO is generated and sent.
    m_radioModel.transmitModel().setPttOffHook([this](TransmitModel::PttRelease release) {
        if (m_radeEooPending && m_radePttRelease.current()) {
            qCDebug(lcRade) << "MainWindow: PttOffHook — EOO already pending, ignoring duplicate";
            return;
        }
        m_radePttRelease = release;
        const quint64 requestId = ++m_radeEooRequestId;
        m_radeEooPending = true;
        qCDebug(lcRade) << "MainWindow: PttOffHook — intercepted requestPttOff, deferring for RADE EOO";
        QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, release, requestId]() {
            if (release.current()) {
                engine->setEooRequested(true, requestId);
            }
        }, Qt::QueuedConnection);
    });

    // Layer 2 — eooFinished: once EOO audio is queued in AudioEngine, close the
    // audio gate (after EOO packets) then wait for the full EOO playout before
    // dropping the carrier. EOO=144ms + silence=60ms + margin=50ms = 254ms.
    connect(m_radeEngine, &RADEEngine::eooFinished, this, [this](quint64 requestId) {
        if (requestId != m_radeEooRequestId) {
            return;
        }
        const TransmitModel::PttRelease release = m_radePttRelease;
        if (!m_radeEooPending || !release.current()) {
            qCDebug(lcRade) << "MainWindow: eooFinished — no pending PTT release (EOO triggered without an intercepted unkey; no carrier to release)";
            return;
        }
        m_radeEooPending = false;
        m_radeTxActive = false;

        // Post setTransmitting(false) AFTER the queued txModemReady(eoo/silence)
        // signals so the audio gate closes only after EOO is in the UDP send buffer.
        if (m_audio)
            QMetaObject::invokeMethod(m_audio, [audio = m_audio, release]() {
                if (release.current()) {
                    audio->setTransmitting(false);
                }
            }, Qt::QueuedConnection);

        constexpr int kEooPlaybackMs = RADEEngine::kEooFrameMs
                                     + RADEEngine::kEooSilenceTailMs
                                     + RADEEngine::kEooTransportMarginMs;
        qCDebug(lcRade) << "MainWindow: RADE eooFinished — deferring xmit 0 by"
                        << kEooPlaybackMs << "ms for EOO playback";
        QTimer::singleShot(kEooPlaybackMs, this, [release]() {
            qCDebug(lcRade) << "MainWindow: RADE EOO playback timer expired — releasing radio PTT";
            release.release();
        });
    });

    // Layer 3 — moxChanged fallback: catches interlock and hardware PTT paths
    // (radio-initiated unkey) that bypass both layers above.
    // tx=true: new over starting — clear pending flag and reset engine EOO state.
    // tx=false + !pending + isTransmitting: unintercepted unkey — request EOO as
    //   best-effort (radio may already be in RX, but at least the app won't hang).
    const TxCoordinator::Producer radeProducer = m_radioModel.registerTxProducer(m_radeEngine);
    const auto beginOver = [this, radeProducer] {
        if (!m_radeEngine || !m_radeEngine->isActive()
            || (m_radeTxActive && !m_radeEooPending)) {
            return;
        }
        ++m_radeEooRequestId;
        if (m_radeFallbackReleaseFence) {
            m_radeFallbackReleaseFence->store(false, std::memory_order_release);
        }
        m_radeEooPending = false;
        m_radeTxActive = true;
        const TxCoordinator::Context context = m_radioModel.captureTxMedia(radeProducer);
        QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, context]() {
            if (context.permitsDispatch(TxCoordinator::monotonicMs())) {
                engine->resetTx(context);
            }
        }, Qt::QueuedConnection);
        QMetaObject::invokeMethod(m_audio, [audio = m_audio, context] {
            audio->setRawMicrophoneContext(context);
        }, Qt::QueuedConnection);
        qCDebug(lcRade) << "MainWindow: MOX asserted — RADE TX state reset for new over";
    };
    // A re-engage during EOO may leave optimistic MOX true and emit no state
    // edge at all. Its explicit intent still has to restart the encoder.
    m_radePttIntentConn = connect(&m_radioModel, &RadioModel::localTransmitEngaged, this, beginOver);
    m_radeMoxFallbackConn = connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this, beginOver](bool tx) {
        if (!m_radeEngine || !m_radeEngine->isActive()) return;
        if (tx) {
            beginOver();
        } else if (!m_radeEooPending && m_radeTxActive) {
            qCDebug(lcRade) << "MainWindow: moxChanged(false) fallback — unintercepted PTT release, requesting EOO";
            m_radeEooPending = true;
            // The radio already unkeyed. Finish the old audio pipeline only;
            // there is no carrier-release authority to borrow from a later TX.
            m_radeFallbackReleaseFence = std::make_shared<std::atomic<bool>>(true);
            const std::shared_ptr<std::atomic<bool>> fence = m_radeFallbackReleaseFence;
            m_radePttRelease = {[fence] { return fence->load(std::memory_order_acquire); }, {}, {}};
            const quint64 requestId = ++m_radeEooRequestId;
            QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, fence, requestId]() {
                if (fence->load(std::memory_order_acquire)) {
                    engine->setEooRequested(true, requestId);
                }
            }, Qt::QueuedConnection);
        }
    });

    // RX path: DAX RX audio -> RADEEngine (worker) -> decoded speech -> speaker (main)
    // Filter by the RADE slice's DAX channel so other slices' DAX audio is ignored.
    // Look up the channel live so it tracks if the user changes DAX assignment.
    int sid = sliceId;
    connect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
            m_radeEngine, [this, sid](int channel, const PcmFrame& frame) {
        const QByteArray pcm = frame.legacyStereo24();
        if (pcm.isEmpty()) {
            return;
        }
        auto* s = m_radioModel.slice(sid);
        if (s && channel == s->daxChannel())
            m_radeEngine->feedRxAudio(channel, pcm);
    }, Qt::QueuedConnection);
    connect(m_radeEngine, &RADEEngine::rxSpeechReady,
            m_audio, &AudioEngine::feedDecodedSpeech, Qt::QueuedConnection);

    // Hold the RADE slice's DAX channel via the centralized manager (#3305).
    // It creates the radio-side stream only if no other consumer (TCI, the
    // DAX bridge) already holds the channel; registration comes from
    // RadioModel's central status path — RADE's old private registration hook
    // had no client_handle filter and could adopt a foreign client's stream.
    {
        SliceModel* radeSlice = m_radioModel.slice(sliceId);
        int daxCh = radeSlice ? radeSlice->daxChannel() : 0;
        if (daxCh >= 1 && daxCh <= 8) {
            m_radeDaxChannel = daxCh;
            m_radioModel.acquireDaxChannel(
                daxCh, PanadapterStream::DaxConsumer::Rade);
        } else {
            qWarning() << "MainWindow: RADE slice" << sliceId
                       << "has no DAX channel assigned — RX audio will not flow";
        }
        // Follow mid-session dax= changes on the RADE slice: RADE stays active
        // across a channel edit (only a mode change deactivates it), and its
        // RX filter already retargets live via s->daxChannel() — so the Rade
        // hold must move with it or the old channel's stream leaks and the
        // new one is never created. Independent of the DAX bridge's
        // reconciler, which is Bridge-only and absent on Windows.
        // (PR #4017 review item 2)
        if (radeSlice) {
            m_radeDaxReconcileConn = connect(
                radeSlice, &SliceModel::daxChannelChanged,
                this, [this](int newCh) {
                auto* ps = m_radioModel.panStream();
                if (!ps) return;
                const int oldCh = m_radeDaxChannel;
                m_radeDaxChannel = (newCh >= 1 && newCh <= 8) ? newCh : 0;
                if (m_radeDaxChannel)
                    ps->acquireDaxChannel(m_radeDaxChannel,
                                          PanadapterStream::DaxConsumer::Rade);
                if (oldCh >= 1 && oldCh <= 8 && oldCh != m_radeDaxChannel)
                    ps->releaseDaxChannel(oldCh,
                                          PanadapterStream::DaxConsumer::Rade);
                qCInfo(lcRade) << "MainWindow: RADE dax hold moved"
                               << oldCh << "->" << m_radeDaxChannel;
            });
        }
    }

    // Restore client-side mic gain for RADE. The radio's mic input is unused in
    // RADE mode so PcMicGain applies regardless of the current mic_selection.
    {
        int gain = AppSettings::instance().value("PcMicGain", 100).toInt();
        m_audio->setPcMicGain(gain);
    }
    m_appletPanel->phoneCwApplet()->setRadeActive(true);

    // Start mic capture if not already running
    if (!m_audio->isTxStreaming()) {
        audioStartTx(m_radioModel.radioAddress(), 4991);
    }

    // RADE status indicator in VFO widget.
    // Use spectrumForSlice() to find the correct pan — in multi-pan layouts
    // spectrum() returns the *active* pan, which may not be the RADE slice's pan.
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            vfo->setRadeActive(true);
            // Show initial unsynchronised state immediately — syncChanged only fires
            // from feedRxAudio() which requires DAX audio to be flowing first.
            vfo->setRadeSynced(false);
            connect(m_radeEngine, &RADEEngine::syncChanged,
                    vfo, &VfoWidget::setRadeSynced);
            connect(m_radeEngine, &RADEEngine::snrChanged,
                    vfo, &VfoWidget::setRadeSnr);
            connect(m_radeEngine, &RADEEngine::freqOffsetChanged,
                    vfo, &VfoWidget::setRadeFreqOffset);
            connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                    vfo, &VfoWidget::setRadeCallsign, Qt::QueuedConnection);
        }
    }

    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true);
        applet->setRadeSynced(false);
        connect(m_radeEngine, &RADEEngine::syncChanged,
                applet, &RadeApplet::setRadeSynced);
        connect(m_radeEngine, &RADEEngine::snrChanged,
                applet, &RadeApplet::setRadeSnr);
        connect(m_radeEngine, &RADEEngine::freqOffsetChanged,
                applet, &RadeApplet::setRadeFreqOffset);
        connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                applet, &RadeApplet::setRadeCallsign, Qt::QueuedConnection);
    }

    // Store far-end callsign received in EOO frame for display / future use.
    connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
            this, [this](const QString& callsign) {
                m_lastRadeRxCallsign = callsign;
                qCDebug(lcRade) << "RADE EOO callsign received:" << callsign;
            });

    // FreeDV Reporter: station reporting when the user has opted in.
    if (AppSettings::instance().value("FreeDvAutoReport", "False").toString() == "True")
        startFreeDvReporting(sliceId);

    qInfo() << "MainWindow: RADE mode activated on slice" << sliceId;
}

void MainWindow::deactivateRADE()
{
    if (m_localFdv) {
        deactivateLocalFdv();
        return;
    }
    // Capture slice ID before any field mutations below clear it.
    const int radeSliceId = m_radeSliceId;

    // Restore audio mute state on the RADE slice
    if (m_radeSliceId >= 0) {
        if (auto* s = m_radioModel.slice(m_radeSliceId)) {
            disconnect(s, &SliceModel::modeChanged,
                       this, &MainWindow::onRadeSliceModeChanged);
            s->setAudioMute(m_radePrevMute);
        }
        // Clear RADE status label and disconnect VFO signal connections before resetting sliceId.
        // Do this here (with m_radeSliceId still valid) rather than in the m_radeEngine block
        // below where the slice ID has already been cleared.
        if (auto* sw = spectrumForSlice(m_radioModel.slice(m_radeSliceId))) {
            if (auto* vfo = sw->vfoWidget(m_radeSliceId)) {
                vfo->setRadeActive(false);
                if (m_radeEngine) {
                    disconnect(m_radeEngine, &RADEEngine::syncChanged,         vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::snrChanged,           vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::freqOffsetChanged,    vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,  vfo, nullptr);
                }
            }
        }
        m_radeSliceId = -1;
    }

    m_radioModel.transmitModel().clearPttOffHook();
    disconnect(m_radeMoxFallbackConn);
    disconnect(m_radePttIntentConn);
    const TransmitModel::PttRelease pendingRelease = m_radePttRelease;
    m_radeEooPending = false;
    m_radeTxActive = false;
    // Leaving RADE during a pending tail must release that tail's own carrier,
    // not abandon it or borrow a newer transmission's authority.
    pendingRelease.release();
    ++m_radeEooRequestId;
    if (m_radeFallbackReleaseFence) {
        m_radeFallbackReleaseFence->store(false, std::memory_order_release);
    }
    m_radioModel.transmitModel().invalidatePttRelease();
    m_radePttRelease = {};

    m_audio->setRadeMode(false);
    syncRadeTransmitDax(false);
    m_radioModel.setDigitalVoiceTxSlice(-1);
    m_audio->clearTxAccumulators();  // flush stale RADE modem data (self-marshals)
    m_appletPanel->phoneCwApplet()->setRadeActive(false);

    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(false);
        if (m_radeEngine) {
            disconnect(m_radeEngine, &RADEEngine::syncChanged,        applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::snrChanged,         applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::freqOffsetChanged,  applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived, applet, nullptr);
        }
    }

    // For hardware mics, reset to full gain — the radio controls hardware levels.
    // PC mic keeps its PcMicGain so SSB sessions are unaffected.
    if (m_radioModel.transmitModel().micSelection() != "PC") {
        m_audio->setPcMicGain(100);
    }
    m_lastRadeRxCallsign.clear();

    if (m_radeEngine) {
        disconnect(m_audio, &AudioEngine::txRawPcmReady,
                   m_radeEngine, nullptr);
        disconnect(m_radeEngine, &RADEEngine::txModemReady,
                   m_audio, nullptr);
        disconnect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
                   m_radeEngine, nullptr);
        disconnect(m_radeEngine, &RADEEngine::rxSpeechReady,
                   m_audio, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooFinished,
                   this, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                   this, nullptr);
        disconnect(m_radeDaxReconcileConn);
        if (m_radeDaxChannel >= 1 && m_radeDaxChannel <= 8) {
            // Release RADE's hold; the centralized manager removes the
            // radio-side stream only when the LAST holder (TCI / DAX bridge /
            // RADE) releases — the ref-counting the old TODO here asked for
            // (#3305).
            m_radioModel.releaseDaxChannel(
                m_radeDaxChannel, PanadapterStream::DaxConsumer::Rade);
            m_radeDaxChannel = 0;
        }
        // Stop on the worker thread, then shut down the thread
        QMetaObject::invokeMethod(m_radeEngine, &RADEEngine::stop,
                                  Qt::BlockingQueuedConnection);
        if (m_radeThread) {
            m_radeThread->quit();
            m_radeThread->wait(2000);
            m_radeThread->deleteLater();
            m_radeThread = nullptr;
        }
        m_radeEngine = nullptr;  // deleteLater handles actual deletion
    }

    stopFreeDvReporting(radeSliceId);

    qInfo() << "MainWindow: RADE mode deactivated";
}

// ── FDV (FreeDV) on this radio: libfdv inside Hl2Backend ────────────────────

void MainWindow::activateLocalFdv(int sliceId)
{
    auto* s = m_radioModel.slice(sliceId);
    if (!s)
        return;
    if (m_localFdv && m_radeSliceId == sliceId)
        return;
    if (m_localFdv)
        deactivateLocalFdv();

    auto& st = fdv::FdvState::instance();
    m_localFdv = true;
    m_radeSliceId = sliceId;
    // Build 400: FreeDV Reporter for the local FDV too (it was wired to the
    // Flex RADE path only -- an ANAN station was never on the list).
    if (AppSettings::instance().value("FreeDvAutoReport", "False").toString() == "True")
        startFreeDvReporting(sliceId);
    st.sliceId = sliceId;
    st.eooRequested = false;
    m_localFdvEooPending = false;
    m_localFdvLastSync = false;
    m_localFdvLastCallSerial = st.rxCallsignSerial;
    m_localFdvLastLabel = st.label();

    // Build 310: FreeDV rides the band's SSB sideband (freeDvSidebandFor:
    // LSB below 10 MHz except 60 m, USB above), both ways; this slice
    // transmits it. The modem works on the demodulated audio, which either
    // sideband delivers the right way up. Tuning to another band moves the
    // sideband with it; any other mode than USB / LSB ends FreeDV.
    if (!s->isTxSlice())
        s->setTxSlice(true);
    // Build 337: remember the operator's SSB filter (as audio Hz) for the way
    // out; from any other mode the SSB default.
    m_localFdvSavedLo = 100;
    m_localFdvSavedHi = 2900;
    if (s->mode() == QLatin1String("USB") || s->mode() == QLatin1String("LSB")) {
        const int a = std::abs(s->filterLow()), b = std::abs(s->filterHigh());
        if (std::max(a, b) > std::min(a, b)) {
            m_localFdvSavedLo = std::min(a, b);
            m_localFdvSavedHi = std::max(a, b);
        }
    }
    m_localFdvSentLo = m_localFdvSentHi = 0;
    // Build 349: the adaptive RX filter would fight the fixed FreeDV band.
    m_localFdvAdaptiveWas = s->adaptiveFilterEnabled();
    if (m_localFdvAdaptiveWas)
        s->setAdaptiveFilterEnabled(false);
    if (const QString sb = freeDvSidebandFor(s->frequency()); s->mode() != sb)
        s->setMode(sb);
    m_localFdvModeConn = connect(s, &SliceModel::modeChanged, this, [this](const QString& mode) {
        if (mode != QLatin1String("USB") && mode != QLatin1String("LSB"))
            deactivateRADE();
    });
    m_localFdvFreqConn = connect(s, &SliceModel::frequencyChanged, this, [this, sliceId](double mhz) {
        auto* sl = m_radioModel.slice(sliceId);
        if (!m_localFdv || !sl)
            return;
        const QString sb = freeDvSidebandFor(mhz);
        if (sl->mode() != sb && (sl->mode() == QLatin1String("USB") || sl->mode() == QLatin1String("LSB")))
            sl->setMode(sb);
    });

    if (auto* sw = spectrumForSlice(s)) {
        if (auto* vfo = sw->vfoWidget(sliceId))
            vfo->setRadeActive(true, st.label());
    }
    if (m_appletPanel) {
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeActive(true, st.label());
    }

    // Hold PTT after release until libfdv has sent the rest of the over (RADE:
    // the end-of-over frame with the callsign), as the Flex RADE path does.
    m_radioModel.transmitModel().setPttOffHook([this](TransmitModel::PttRelease release) {
        auto& fs = fdv::FdvState::instance();
        if (!fs.txActive) {
            release.release();
            return;
        }
        m_localFdvRelease = release;
        m_localFdvEooPending = true;
        fs.eooRequested = true;
        m_localFdvEooClock.start();
    });

    if (!m_localFdvTimer) {
        m_localFdvTimer = new QTimer(this);
        m_localFdvTimer->setInterval(50);
        connect(m_localFdvTimer, &QTimer::timeout, this, [this] { localFdvTick(); });
    }
    m_localFdvTimer->start();
    applyLocalFdvPassband();
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshModeDisplay();   // build 340
    if (m_appletPanel && m_appletPanel->phoneCwApplet())
        m_appletPanel->phoneCwApplet()->setAlcGaugeAsMod(true);   // build 350
    qInfo() << "MainWindow: FDV activated on slice" << sliceId << st.label();
}

// ANAN fork build 337 (operator, 13.11: "the FreeDV filter is just the SSB
// one, not even as wide as the signal: make it the width of the sub-mode,
// centred on the signal, no zero-frequency line, the flag centred above it;
// as MicronSDR does, but on the lower sideband below 10 MHz").
// MicronSDR (micronsdr.cpp fdvBand, OnPitch): the receive filter is the band
// of the FreeDV mode, centred 1500 Hz from the dial, +100 Hz each side, and it
// is not the operator's to change while FreeDV runs. Here that band goes on
// the sideband in use; called from the 50 ms tick, so a sub-mode, sideband or
// band change -- or a dragged edge -- is put right at once.
void MainWindow::applyLocalFdvPassband()
{
    auto* s = m_radioModel.slice(m_radeSliceId);
    if (!m_localFdv || !s)
        return;
    const bool lsb = s->mode() == QLatin1String("LSB");
    if (!lsb && s->mode() != QLatin1String("USB"))
        return;
    int lo = 0, hi = 0;
    fdv::fdvRxBandHz(fdv::FdvState::instance().subMode, &lo, &hi);
    if (lsb) {
        const int t = lo;
        lo = -hi;
        hi = -t;
    }
    if (s->filterLow() != lo || s->filterHigh() != hi) {
        // Once per change; again after 500 ms if the radio did not take it.
        if (lo != m_localFdvSentLo || hi != m_localFdvSentHi
            || !m_localFdvFilterClock.isValid() || m_localFdvFilterClock.elapsed() > 500) {
            m_localFdvSentLo = lo;
            m_localFdvSentHi = hi;
            m_localFdvFilterClock.start();
            s->setFilterWidth(lo, hi);
        }
    }
    if (auto* sw = spectrumForSlice(s))
        sw->setSliceOverlayFdvCenter(m_radeSliceId, lsb ? -fdv::kFdvCenterHz : fdv::kFdvCenterHz);
}

void MainWindow::localFdvTick()
{
    if (!m_localFdv)
        return;
    auto& st = fdv::FdvState::instance();
    // End of over: release PTT once libfdv has played everything out (cap
    // 1.5 s in case the audio stopped flowing).
    if (m_localFdvEooPending
        && (!st.txActive || m_localFdvEooClock.elapsed() > 1500)) {
        m_localFdvEooPending = false;
        st.eooRequested = false;
        const TransmitModel::PttRelease release = m_localFdvRelease;
        m_localFdvRelease = {};
        release.release();
    }
    applyLocalFdvPassband();   // build 337
    auto* s = m_radioModel.slice(m_radeSliceId);
    VfoWidget* vfo = nullptr;
    if (auto* sw = spectrumForSlice(s))
        vfo = sw->vfoWidget(m_radeSliceId);
    const QString label = st.label();
    if (label != m_localFdvLastLabel) {
        m_localFdvLastLabel = label;
        if (vfo)
            vfo->setRadeActive(true, label);
        m_localFdvLastSync = !st.sync;   // force the badge to redraw
    }
    if (st.sync != m_localFdvLastSync) {
        m_localFdvLastSync = st.sync;
        if (vfo)
            vfo->setRadeSynced(st.sync);
    }
    if (st.sync && vfo) {
        vfo->setRadeSnr(st.snrDb);
        if (st.subMode == static_cast<int>(fdv::FdvSubMode::RADE))
            vfo->setRadeFreqOffset(st.freqOffsetHz);
    }
    if (st.rxCallsignSerial != m_localFdvLastCallSerial) {
        m_localFdvLastCallSerial = st.rxCallsignSerial;
        if (vfo)
            vfo->setRadeCallsign(st.rxCallsign);
    }
    localFdvReport();
}

// Build 401: the local FDV's reception to FreeDV Reporter -- the mode, the
// sync, the SNR while in sync and the callsign received -- what the Flex RADE
// path sends from its engine's signals (startFreeDvReporting). The client
// sends an rx report once a second while in sync, and at once on a callsign.
void MainWindow::localFdvReport()
{
#ifdef HAVE_WEBSOCKETS
    if (!m_freedvClient || m_freedvReportingSliceId < 0 || m_freedvReportingSliceId != m_radeSliceId) {
        m_fdvRepSync = m_fdvRepCallSerial = m_fdvRepMode = -1;   // sent again when reporting starts
        return;
    }
    const auto& st = fdv::FdvState::instance();
    if (st.subMode != m_fdvRepMode) {
        m_fdvRepMode = st.subMode;
        const QString mode = st.subMode == static_cast<int>(fdv::FdvSubMode::RADE)
            ? QStringLiteral("RADEV1") : QString::fromLatin1(fdv::fdvSubModeName(st.subMode));
        QMetaObject::invokeMethod(m_freedvClient, [this, mode] { m_freedvClient->setReportMode(mode); });
    }
    const int sync = st.sync ? 1 : 0;
    if (sync != m_fdvRepSync) {
        m_fdvRepSync = sync;
        QMetaObject::invokeMethod(m_freedvClient, [this, sync] { m_freedvClient->updateRxSynced(sync != 0); });
    }
    // (the timer is 50 ms; the client reports once a second)
    if (st.sync && ++m_fdvRepSnrTick >= 10) {
        m_fdvRepSnrTick = 0;
        const float snr = st.snrDb;
        QMetaObject::invokeMethod(m_freedvClient, [this, snr] { m_freedvClient->updateRxSnr(snr); });
    }
    if (st.rxCallsignSerial != m_fdvRepCallSerial) {
        const bool first = m_fdvRepCallSerial < 0;
        m_fdvRepCallSerial = st.rxCallsignSerial;
        const QString call = st.rxCallsign.trimmed();
        if (!first && !call.isEmpty())
            QMetaObject::invokeMethod(m_freedvClient, [this, call] { m_freedvClient->updateRxCallsign(call); });
    }
#endif
}

void MainWindow::deactivateLocalFdv()
{
    auto& st = fdv::FdvState::instance();
    const int sliceId = m_radeSliceId;
    stopFreeDvReporting(sliceId);   // build 400
    st.sliceId = -1;
    st.eooRequested = false;
    m_radioModel.transmitModel().clearPttOffHook();
    if (m_localFdvEooPending) {
        m_localFdvEooPending = false;
        const TransmitModel::PttRelease release = m_localFdvRelease;
        m_localFdvRelease = {};
        release.release();
    }
    disconnect(m_localFdvModeConn);
    disconnect(m_localFdvFreqConn);   // build 310
    if (m_localFdvTimer)
        m_localFdvTimer->stop();
    if (auto* s = m_radioModel.slice(sliceId)) {
        if (auto* sw = spectrumForSlice(s)) {
            if (auto* vfo = sw->vfoWidget(sliceId))
                vfo->setRadeActive(false);
            sw->setSliceOverlayFdvCenter(sliceId, 0);   // build 337
        }
        // Build 337: back to the SSB filter the operator had. Another mode
        // has brought its own passband already.
        if (m_localFdvAdaptiveWas) {   // build 349
            m_localFdvAdaptiveWas = false;
            s->setAdaptiveFilterEnabled(true);
        }
        if (s->mode() == QLatin1String("USB"))
            s->setFilterWidth(m_localFdvSavedLo, m_localFdvSavedHi);
        else if (s->mode() == QLatin1String("LSB"))
            s->setFilterWidth(-m_localFdvSavedHi, -m_localFdvSavedLo);
    }
    if (m_appletPanel) {
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeActive(false);
    }
    m_localFdv = false;
    m_radeSliceId = -1;
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshModeDisplay();   // build 340
    if (m_appletPanel && m_appletPanel->phoneCwApplet())
        m_appletPanel->phoneCwApplet()->setAlcGaugeAsMod(false);   // build 350
    qInfo() << "MainWindow: FDV deactivated";
}

void MainWindow::syncRadeTransmitDax(bool radeOwnsTx)
{
    // RADE's modem audio goes out on the dax_tx stream, which the radio only
    // modulates while `transmit dax=1`. On macOS / PipeWire builds the
    // slice-mode sync in MainWindow_Wiring already sets it for the DIGU/DIGL
    // slice RADE runs on and clears it on the way back to voice. Elsewhere
    // nothing sets it, so RADE keyed a silent carrier until the operator
    // pressed DAX, and then voice was silent until they turned it off again
    // (#6579). Hold the flag only while RADE's slice is the TX slice. The
    // RadioModel table hands back what the operator had, so a SmartSDR DAX2
    // user's setting survives (#2315), and a TCI over that overlaps RADE
    // cannot clear it out from under RADE (#6538).
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
    Q_UNUSED(radeOwnsTx);
#else
    constexpr auto kRade = RadioModel::DaxTxFlagHolder::Rade;
    // This runs on every slice mode and TX-slice change; acquiring again
    // would re-assert dax=1 over an operator who turned DAX off mid-RADE.
    if (radeOwnsTx && m_radioModel.hasCommandPlane()) {
        if (!m_radioModel.transmitDaxHeldBy(kRade)) {
            m_radioModel.acquireTransmitDax(kRade);
        }
    } else {
        m_radioModel.releaseTransmitDax(kRade);
    }
#endif
}

void MainWindow::onRadeSliceModeChanged(const QString& mode)
{
    // Fired when the RADE slice's mode changes via any path — TCI, profile
    // load, remote SmartSDR client. RADE requires DIGU or DIGL; deactivate
    // if the mode leaves that family so audio_mute is always restored.
    if (mode != "DIGU" && mode != "DIGL")
        deactivateRADE();
}

void MainWindow::activateFdvDisplay(int sliceId)
{
    if (m_fdvDisplaySliceId == sliceId)
        return;

    if (m_fdvDisplaySliceId >= 0)
        deactivateFdvDisplay();

    m_fdvDisplaySliceId = sliceId;

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    if (auto* sw = spectrumForSlice(s)) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            vfo->setRadeActive(true, QStringLiteral("FreeDV"));
            vfo->setRadeSynced(false);
        }
    }

#ifdef HAVE_RADE
    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true, QStringLiteral("FreeDV"));
        applet->setRadeSynced(false);
    }
#endif

    m_fdvSnrMeterIndex = m_radioModel.meterModel()
                             .findMeter("EXT_WVF", "FreeDV_SNR");

    connect(&m_radioModel.meterModel(), &MeterModel::meterUpdated,
            this, &MainWindow::onFdvMeterUpdated,
            Qt::UniqueConnection);
    connect(&m_radioModel, &RadioModel::metersChanged,
            this, &MainWindow::onFdvMetersChanged,
            Qt::UniqueConnection);

    m_fdvSynced = false;
    qCInfo(lcGui) << "MainWindow: FreeDV display activated on slice" << sliceId;
}

void MainWindow::deactivateFdvDisplay()
{
    if (m_fdvDisplaySliceId < 0)
        return;

    if (auto* s = m_radioModel.slice(m_fdvDisplaySliceId)) {
        if (auto* sw = spectrumForSlice(s)) {
            if (auto* vfo = sw->vfoWidget(m_fdvDisplaySliceId))
                vfo->setRadeActive(false);
        }
    }

#ifdef HAVE_RADE
    if (auto* applet = m_appletPanel->radeApplet())
        applet->setRadeActive(false);
#endif

    disconnect(&m_radioModel.meterModel(), &MeterModel::meterUpdated,
               this, &MainWindow::onFdvMeterUpdated);
    disconnect(&m_radioModel, &RadioModel::metersChanged,
               this, &MainWindow::onFdvMetersChanged);

    m_fdvDisplaySliceId = -1;
    m_fdvSnrMeterIndex  = -1;
    m_fdvSynced         = false;
    qCInfo(lcGui) << "MainWindow: FreeDV display deactivated";
}

void MainWindow::onFdvMeterUpdated(int index, float value)
{
    if (index != m_fdvSnrMeterIndex || m_fdvDisplaySliceId < 0)
        return;

    auto* s = m_radioModel.slice(m_fdvDisplaySliceId);
    if (!s) return;
    auto* sw = spectrumForSlice(s);
    if (!sw) return;
    auto* vfo = sw->vfoWidget(m_fdvDisplaySliceId);
    if (!vfo) return;

    const bool synced = (value > -98.9f);
    if (synced != m_fdvSynced) {
        m_fdvSynced = synced;
        vfo->setRadeSynced(synced);
#ifdef HAVE_RADE
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeSynced(synced);
#endif
    }
    if (synced) {
        vfo->setRadeSnr(value);
#ifdef HAVE_RADE
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeSnr(value);
#endif
    }
}

void MainWindow::onFdvMetersChanged()
{
    m_fdvSnrMeterIndex = m_radioModel.meterModel()
                             .findMeter("EXT_WVF", "FreeDV_SNR");
}

void MainWindow::startFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    // RADE without WebSockets: reporter client doesn't exist, no-op. (#2204)
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient) return;
    if (m_freedvReportingSliceId == sliceId)
        return;   // build 400: already reporting this receiver (the Visible button)

    auto& cs = AppSettings::instance();

    // Callsign: prefer radio-stored value if "Use radio" is set and it's populated.
    QString callsign;
    if (cs.value("FreeDvUseRadioCallsign", "True").toString() == "True"
            && !m_radioModel.callsign().isEmpty()) {
        callsign = m_radioModel.callsign();
    } else {
        callsign = cs.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
    }

    // Grid: GPS (if hardware present, locked, and user prefers it), else user-saved.
    QString grid;
    if (cs.value("FreeDvUseGpsGrid", "True").toString() == "True"
            && m_radioModel.hasGpsHardware()
            && !m_radioModel.gpsGrid().isEmpty()) {
        grid = m_radioModel.gpsGrid();
    } else {
        grid = cs.value("FreeDvMyGrid", "").toString().trimmed().toUpper();
    }

    // Refuse to broadcast placeholder data to the public FreeDV Reporter
    // map — the dialog already validates this when the user toggles the
    // checkbox, but RADE auto-activation can hit this path without going
    // through the toggle, so guard here too.
    // Build 400: what the operator has already typed elsewhere in this
    // program, before giving up -- the FDV applet's Text (the callsign sent
    // with FreeDV) and the FTX window's My call / My locator.
    if (callsign.isEmpty() || grid.isEmpty()) {
        const QSettings ftx(QDir::homePath() + QStringLiteral("/AetherSDR-FTX/Options.ini"), QSettings::IniFormat);
        if (callsign.isEmpty())
            callsign = fdv::FdvState::instance().callsign.trimmed().toUpper();
        // Build 1162: OUR ERROR (400) -- the FTX window keeps them in its
        // group [FT]; "MyCall" / "MyGrid" alone were never there.
        if (callsign.isEmpty())
            callsign = ftx.value(QStringLiteral("FT/MyCall")).toString().trimmed().toUpper();
        if (grid.isEmpty())
            grid = ftx.value(QStringLiteral("FT/MyGrid")).toString().trimmed().toUpper();
    }
    if (callsign.isEmpty() || grid.isEmpty()) {
        statusBar()->showMessage(QStringLiteral("FreeDV Reporter: set a callsign and a locator first "
                                                "(SpotHub, FreeDV tab) -- this station is not shown"), 8000);
        qCWarning(lcDxCluster)
            << "FreeDvReporting: refusing to enable — callsign or grid empty"
            << "(callsign='" << callsign << "', grid='" << grid << "')";
        return;
    }

    const QString message = cs.value("FreeDvMyMessage", "").toString();
    // Build 402 (operator, 14.11): "Aether ugly fork" and the build number,
    // not to be confused with the original program.
    const QString swVer   = forkDisplayVersion();
    const double  freqMhz = m_radioModel.slice(sliceId)
                            ? m_radioModel.slice(sliceId)->frequency() : 0.0;

    // Auto-start the WebSocket connection if not already running — reporting is
    // independent of the user's FreeDV spot subscription.
    if (!m_freedvClient->isConnected())
        QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->startConnection(); });

    m_freedvReportingSliceId = sliceId;
    QMetaObject::invokeMethod(m_freedvClient,
        [this, callsign, grid, message, swVer, freqMhz] {
            m_freedvClient->enableReporting(callsign, grid, message, swVer, freqMhz);
        });

    // TX report: evaluate tune/ATU guard on the main thread so we never report
    // a tune or ATU cycle as a voice transmission.
    m_freedvMoxConn = connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this](bool tx) {
                const TransmitModel& txm = m_radioModel.transmitModel();
                if (txm.isTuning() || txm.atuStatus() == ATUStatus::InProgress)
                    return;
                QMetaObject::invokeMethod(m_freedvClient, [this, tx] {
                    m_freedvClient->reportTxState(tx);
                });
            });

    if (m_radeEngine) {
        connect(m_radeEngine, &RADEEngine::snrChanged,
                m_freedvClient, &FreeDvClient::updateRxSnr, Qt::QueuedConnection);
        connect(m_radeEngine, &RADEEngine::syncChanged,
                m_freedvClient, &FreeDvClient::updateRxSynced, Qt::QueuedConnection);
        connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                m_freedvClient, &FreeDvClient::updateRxCallsign, Qt::QueuedConnection);
    }
    if (SliceModel* radeSlice = m_radioModel.slice(sliceId)) {
        connect(radeSlice, &SliceModel::frequencyChanged,
                m_freedvClient, &FreeDvClient::reportFreqChange, Qt::QueuedConnection);
    }
#endif  // HAVE_WEBSOCKETS
}

void MainWindow::stopFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient) return;
    m_freedvReportingSliceId = -1;

    disconnect(m_freedvMoxConn);
    if (m_radeEngine) {
        disconnect(m_radeEngine, &RADEEngine::snrChanged,           m_freedvClient, nullptr);
        disconnect(m_radeEngine, &RADEEngine::syncChanged,          m_freedvClient, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,  m_freedvClient, nullptr);
    }
    if (auto* radeSlice = m_radioModel.slice(sliceId))
        disconnect(radeSlice, &SliceModel::frequencyChanged, m_freedvClient, nullptr);

    QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->disableReporting(); });
#endif
}

#endif  // HAVE_RADE

#ifdef HAVE_WEBSOCKETS
// Build 400 (operator, 14.11: "leave Track alone; the button simply blocks
// the visibility"): the FDV applet's "Visible" button is whether this station
// is shown on FreeDV Reporter -- the setting FreeDvAutoReport (SpotHub's
// "Enable FreeDV Reporter reporting when FDV is active"). On: reported while
// FDV is on (now, if it is); off: never, and taken off the list at once.
void MainWindow::setFreeDvVisible(bool on)
{
    if (!m_freedvClient)
        return;
    auto& as = AppSettings::instance();
    as.setValue("FreeDvAutoReport", on ? "True" : "False");
    as.save();
    if (m_radeSliceId < 0)
        return;
    if (on)
        startFreeDvReporting(m_radeSliceId);
    else
        stopFreeDvReporting(m_radeSliceId);
}

// Build 415 (operator, 15.11): the applet's "Reporter" button opens the window
// and, when it is open, closes it. The menus keep showFreeDvReporter (open /
// bring to front).
void MainWindow::toggleFreeDvReporter()
{
    if (m_freedvReporterDialog && m_freedvReporterDialog->isVisible()) {
        m_freedvReporterDialog->close();
        return;
    }
    showFreeDvReporter();
}

void MainWindow::showFreeDvReporter()
{
    if (!m_freedvReporterDialog) {
        m_freedvReporterDialog = new FreeDvReporterDialog(this);
        connect(m_freedvClient, &FreeDvClient::stationsCleared,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationsCleared,
                Qt::QueuedConnection);
        connect(m_freedvClient, &FreeDvClient::stationUpdated,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationUpdated,
                Qt::QueuedConnection);
        connect(m_freedvClient, &FreeDvClient::stationRemoved,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationRemoved,
                Qt::QueuedConnection);
        // Status message (#4231) — the client lives on m_spotThread, so the
        // send hops threads via invokeMethod (mirrors the SpotHub wiring in
        // MainWindow_Menus.cpp), and the enable/disable state comes back over
        // a queued connection.
        connect(m_freedvReporterDialog, &FreeDvReporterDialog::messageChanged,
                this, [this](const QString& msg) {
            QMetaObject::invokeMethod(m_freedvClient,
                                      [this, msg] { m_freedvClient->updateMessage(msg); });
        });
        connect(m_freedvClient, &FreeDvClient::reportingStateChanged,
                m_freedvReporterDialog, &FreeDvReporterDialog::setReportingActive,
                Qt::QueuedConnection);
        connect(m_freedvReporterDialog, &FreeDvReporterDialog::tuneRequested,
                this, [this](double freqMhz) {
            auto* sl = activeSlice();
            if (!sl) return;
            // Don't force RADE on a frequency the slice never actually moved
            // to — pointless if the tune itself was refused (#4125 review).
            if (tuneBlockedByGuards(sl))
                return;
            applyTuneRequest(sl, freqMhz, TuneIntent::AbsoluteJump, "freedv-reporter");
#ifdef HAVE_RADE
            // activateRADE() needs HAVE_RADE and a PanadapterStream (Flex);
            // elsewhere it would pop a blocking warning on every double-click, so
            // skip it. Uses the DX Cluster SpotAutoSwitchMode gate (#2298, #4125).
            if (m_radioModel.panStream()
                    && AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() == "True")
                activateRADE(sl->sliceId());
#endif
        });
        // Build 398: the dialog's "Enable" button -- the connection itself.
        // Kept as SpotHub's Auto-Start, so it comes back as it was left.
        connect(m_freedvReporterDialog, &FreeDvReporterDialog::enableRequested, this, [this](bool on) {
            auto& as = AppSettings::instance();
            as.setValue("FreeDvAutoStart", on ? "True" : "False");
            as.save();
            if (!on)   // build 507: switched off by hand -- its spots go
                removeClientSpotsOfSource(QStringLiteral("FreeDV"));
            QMetaObject::invokeMethod(m_freedvClient, [this, on] {
                if (on)
                    m_freedvClient->startConnection();
                else
                    m_freedvClient->stopConnection();
            });
        });
        connect(m_freedvClient, &FreeDvClient::started, m_freedvReporterDialog,
                [dlg = m_freedvReporterDialog] { dlg->setConnectionActive(true); }, Qt::QueuedConnection);
        connect(m_freedvClient, &FreeDvClient::stopped, m_freedvReporterDialog,
                [dlg = m_freedvReporterDialog] { dlg->setConnectionActive(false); }, Qt::QueuedConnection);
        m_freedvReporterDialog->setConnectionActive(m_freedvClient->isConnected());

        // Seed: reporting may already be on when the dialog is first opened.
        m_freedvReporterDialog->setReportingActive(
            m_freedvClient->isReportingEnabled());
        if (auto* s = activeSlice())
            m_freedvReporterDialog->setActiveSlice(s);
        // Seed with current state — bulk_update fires at connect time, before the
        // dialog exists. Without this, the table fills slowly from live events only.
        for (const auto& [sid, info] : m_freedvClient->stations().asKeyValueRange())
            m_freedvReporterDialog->onStationUpdated(sid, info);
    }
    // Resolve GPS-aware grid every open — same logic as startFreeDvReporting()
    // so km/Hdg columns work when GPS grid is active and never written to AppSettings.
    {
        auto& cs = AppSettings::instance();
        QString grid;
        if (cs.value("FreeDvUseGpsGrid", "True").toString() == "True"
                && m_radioModel.hasGpsHardware()
                && !m_radioModel.gpsGrid().isEmpty()) {
            grid = m_radioModel.gpsGrid();
        } else {
            grid = cs.value("FreeDvMyGrid", "").toString().trimmed().toUpper();
        }
        if (grid.isEmpty())
            grid = m_freedvClient->myGrid();
        m_freedvReporterDialog->setMyGrid(grid);
    }
    // Re-read the message every open so an edit made in SpotHub's FreeDV tab
    // (same FreeDvMyMessage setting) doesn't leave this field stale (#4231).
    m_freedvReporterDialog->reloadMessage();
    m_freedvReporterDialog->show();
    m_freedvReporterDialog->raise();
    m_freedvReporterDialog->activateWindow();
}
#endif

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
bool MainWindow::startDax()
{
    if (m_daxBridge) return true;

    bool nativeReceive = false;
#ifdef HAVE_WEBSOCKETS
    nativeReceive = m_radioModel.backendCapabilities().receiveAudioExport.has_value() && tciServer();
#endif
    if (!nativeReceive && !m_radioModel.panStream()) {
        qCDebug(lcDax) << "MainWindow: DAX unavailable for this backend/build";
        return false;
    }

#ifdef Q_OS_MACOS
    // Only start if the macOS HAL driver bundle is installed.
    if (!macDaxDriverInstalled()) {
        qWarning() << "MainWindow: DAX HAL plugin not installed";
        QMessageBox::warning(this, "DAX Audio Driver Missing",
            "The AetherSDR DAX audio driver is not installed on this Mac.\n\n"
            "Install the DAX Virtual Audio Driver from the AetherSDR DMG package, "
            "then enable DAX again.");
        return false;
    }
#endif

    m_daxBridge = new DaxBridge(this);
    // Open only as many DAX RX devices as the radio has slices — the audio
    // device list follows the radio (#4854). maxSlices() is known here: this
    // runs on the 3 s post-connect timer, well after the radio reported it.
    if (!m_daxBridge->open(m_radioModel.maxSlices(), nativeReceive)) {
        qWarning() << "MainWindow: failed to open DAX audio bridge";
        QMessageBox::warning(this, "DAX Audio Bridge Error",
            "AetherSDR could not open the DAX audio bridge.\n\n"
            "If the DAX driver was just installed, quit and relaunch AetherSDR and try again.");
        delete m_daxBridge;
        m_daxBridge = nullptr;
        return false;
    }

    // Stream status registration now lives in ONE place —
    // RadioModel::handleDaxRxStreamRegistry (#3305) — instead of per-consumer
    // statusReceived hooks with divergent filtering.

    if (!nativeReceive) {
        // Acquire DAX channels only for slices with a channel assigned.
        // FlexLib creates streams on demand, not all 8 unconditionally.
        // Creating unused streams causes the radio to round-robin audio
        // across all of them, starving the active channels.
        m_daxSliceLastCh.clear();
        for (auto* s : m_radioModel.slices()) {
            int ch = s->daxChannel();
            m_daxSliceLastCh[s->sliceId()] = ch;
            if (ch >= 1 && ch <= 8) {
                m_radioModel.acquireDaxChannel(
                    ch, PanadapterStream::DaxConsumer::Bridge);
            }
        }

        // #2895: the one-shot loop above only covers slices that ALREADY have a
        // DAX channel at bridge startup (typically just slice 0 / DAX 1). When the
        // user later assigns DAX 2-4 to another slice via the UI, SliceModel only
        // sends `slice set <id> dax=<ch>` — it never sends `stream create
        // type=dax_rx`, so the radio never registers a DAX client (dax_clients
        // stays 0) and sends silence. React to per-slice channel changes here and
        // create/remove the DAX RX stream on demand, mirroring the TCI path
        // (TciServer::ensureDaxForTci, #1331/#1439) and FlexLib
        // RequestDAXRXAudioStream(channel).
        for (auto* s : m_radioModel.slices()) {
            wireDaxSlice(s);
        }
        m_daxSliceConns.append(connect(&m_radioModel, &RadioModel::sliceAdded,
                                       this, [this](SliceModel* s) {
            if (!m_daxBridge || !s) return;
            // Let onDaxChannelChanged() see a 0 -> channel transition for slices
            // restored with DAX already assigned.
            m_daxSliceLastCh[s->sliceId()] = 0;
            wireDaxSlice(s);
            // A slice can arrive already carrying a DAX channel (radio profile
            // restore); make sure its stream exists too.
            if (s->daxChannel() >= 1 && s->daxChannel() <= 8) {
                onDaxChannelChanged(s, s->daxChannel());
            }
        }));
        // A slice removed out from under us (pan close, foreign client, profile
        // load) never fires daxChannelChanged — release its channel here or the
        // bridge holds it until stopDax (a silent radio-side orphan, #3305).
        m_daxSliceConns.append(connect(&m_radioModel, &RadioModel::sliceRemoved,
                                       this, [this](int sliceId) {
            if (!m_daxBridge) return;
            const int ch = m_daxSliceLastCh.take(sliceId);
            if (ch < 1 || ch > DaxBridge::NUM_CHANNELS) { return; }
            for (auto* s : m_radioModel.slices()) {
                if (s && s->daxChannel() == ch) return;  // channel hopped slices
            }
            m_radioModel.releaseDaxChannel(
                ch, PanadapterStream::DaxConsumer::Bridge);
        }));

        // Wire DAX RX: PanadapterStream routes registered DAX streams here
        connect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
                m_daxBridge, [bridge = m_daxBridge](int channel, const PcmFrame& frame) {
            const QByteArray pcm = frame.legacyStereo24();
            if (!pcm.isEmpty()) {
                bridge->feedDaxAudio(channel, pcm);
            }
        });
    }

    // DAX-IQ stream-status routing, the VITA-49 IQ feed, level meter, and the
    // enable/disable/rate connections are wired ONCE at construction (see the
    // "DAX IQ wiring (all platforms)" block in the constructor) — they are
    // independent of the audio bridge and must outlive a DAX-audio stop, so
    // they are deliberately NOT wired here. Persisted-enabled IQ channels are
    // restored by the applet itself on connect (restoreEnabledChannels), which
    // now runs after the construction-time wiring on every platform.

    // Wire DAX level meters
    connect(m_daxBridge, &DaxBridge::daxRxLevel,
            m_appletPanel->daxApplet(), &DaxApplet::setDaxRxLevel);
    connect(m_daxBridge, &DaxBridge::daxTxLevel,
            m_appletPanel->daxApplet(), &DaxApplet::setDaxTxLevel);

    // Wire DAX gain sliders
    connect(m_appletPanel->daxApplet(), &DaxApplet::daxRxGainChanged,
            m_daxBridge, &DaxBridge::setChannelGain);
    connect(m_appletPanel->daxApplet(), &DaxApplet::daxTxGainChanged,
            m_daxBridge, &DaxBridge::setTxGain);

    // Apply saved gains to the bridge
    auto& ss = AppSettings::instance();
    for (int i = 1; i <= 8; ++i)
        m_daxBridge->setChannelGain(i, ss.value(QStringLiteral("DaxRxGain%1").arg(i), "0.5").toString().toFloat());
    m_daxBridge->setTxGain(ss.value("DaxTxGain", "0.5").toString().toFloat());

#ifdef HAVE_WEBSOCKETS
    if (nativeReceive) {
        auto* receive = new DaxReceiveModel(m_radioModel, *tciServer(), m_daxBridge);
        connect(receive, &DaxReceiveModel::audioReady, m_daxBridge, &DaxBridge::feedDaxAudio);
        connect(receive, &DaxReceiveModel::channelReset, m_daxBridge, &DaxBridge::resetRxChannel);
        connect(receive, &DaxReceiveModel::channelSliceChanged, m_appletPanel->daxApplet(),
                [this](int channel, int sliceId) {
            m_appletPanel->daxApplet()->setReceiveChannelSlice(channel,m_radioModel.slice(sliceId));
        });
        receive->setEnabled(true);
        qCInfo(lcDax) << "MainWindow: starting receive-only DAX audio bridge";
        return true;
    }
#endif

    // Wire DAX TX: apps → bridge → AudioEngine → VITA-49.
    // AudioEngine chooses packet format/routing based on DaxTxLowLatency.
    // This is one configured shared endpoint, not an inferred process identity.
    const TxCoordinator::Producer daxProducer = m_radioModel.registerTxProducer(m_daxBridge);
    connect(&m_radioModel, &RadioModel::localTransmitEngaged, m_daxBridge,
            [this, bridge = m_daxBridge, daxProducer] {
        bridge->setTxContext(m_radioModel.captureTxMedia(daxProducer));
    });
    connect(m_daxBridge, &DaxBridge::txAudioReady,
            this, [this](const QByteArray& pcm, const TxCoordinator::Context& context) {
        if (m_audio->isRadeMode()) return;
        if (!m_audio->isDaxTxMode()) return;
        QMetaObject::invokeMethod(m_audio, [audio = m_audio, pcm, context] {
            audio->feedDaxTxAudio(pcm, context);
        });
    });

    // Save current mic selection before forcing PC audio source.
    m_savedMicSelection = m_radioModel.transmitModel().micSelection();

    // Default to the radio-native DAX route (dax=1, int16 mono).  RADE
    // mode overrides this to the low-latency route via setRadeMode()
    // when the user enters RADE — see AudioEngine::setRadeMode().
    m_audio->setDaxTxUseRadioRoute(true);
    m_radioModel.ensureDaxTxStream(DaxTxRequestReason::HostedDaxBridge);
    m_radioModel.sendCommand("transmit set mic_selection=PC");
    // Don't force dax=1 here — radio-side DAX flag follows mode changes
    // via updateDaxTxMode(). Bridge up ≠ DAX TX active. (#534)

    qInfo() << "MainWindow: starting DAX audio bridge";
    return true;
}

void MainWindow::stopDax()
{
    if (!m_daxBridge) return;

    const bool receiveOnly = m_daxBridge->isReceiveOnly();
    if (!receiveOnly) {
        m_audio->setDaxTxMode(false);
        m_audio->clearTxAccumulators();  // self-marshals
    }

    // #2895: drop the per-slice daxChannelChanged / sliceAdded reactions wired
    // in startDax() so they don't fire against a torn-down bridge.
    for (const auto& c : m_daxSliceConns) {
        disconnect(c);
    }
    m_daxSliceConns.clear();
    m_daxSliceLastCh.clear();

    if (m_radioModel.panStream()) {
        disconnect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady, m_daxBridge, nullptr);
    }
    disconnect(m_daxBridge, &DaxBridge::txAudioReady,
               this, nullptr);

    // Release every channel the bridge holds. PanadapterStream removes a
    // radio-side stream only when the LAST holder releases, so a channel TCI
    // or RADE still uses survives a bridge teardown — the #3363/#2886 failure
    // class, now enforced structurally instead of by cross-consumer peeking
    // (#3305).
    if (!receiveOnly) {
        m_radioModel.releaseAllDaxChannels(PanadapterStream::DaxConsumer::Bridge);
    }

    // Restore original mic selection
    if (!receiveOnly && !m_savedMicSelection.isEmpty() && m_savedMicSelection != "PC") {
        m_radioModel.sendCommand(QString("transmit set mic_selection=%1").arg(m_savedMicSelection));
    }

    if (receiveOnly) {
        for (int channel = 1; channel <= DaxBridge::NUM_CHANNELS; ++channel) {
            m_appletPanel->daxApplet()->setReceiveChannelSlice(channel,nullptr);
        }
    }
    m_daxBridge->close();
    delete m_daxBridge;
    m_daxBridge = nullptr;
    qInfo() << "MainWindow: stopping DAX audio bridge";
}

// #2895: connect one slice's daxChannelChanged so a DAX channel (re)assigned
// after the bridge is already up still gets a radio-side DAX RX stream.
void MainWindow::wireDaxSlice(SliceModel* slice)
{
    if (!slice) return;
    m_daxSliceConns.append(connect(slice, &SliceModel::daxChannelChanged,
                                   this, [this, slice](int newCh) {
        if (!m_daxBridge) return;  // bridge torn down — ignore late signals
        onDaxChannelChanged(slice, newCh);
    }));
}

// Reconcile a slice's DAX channel change (fires on real changes from both the
// UI setter and the radio echo) into refcounted acquire/release on
// PanadapterStream, and NOTHING ELSE (#3305, #4009). The radio answers a
// re-assert with a transient dax=0/dax=<ch> pair (state-machines.md §7.4), so
// sending commands from this echo path loops. The #1439 re-assert in
// RadioModel::handleDaxRxStreamRegistry is one-shot per stream via
// m_nudgedDaxStreams (#4383).
void MainWindow::onDaxChannelChanged(SliceModel* slice, int newCh)
{
    if (!slice || !m_daxBridge) return;
    auto* ps = m_radioModel.panStream();
    if (!ps) return;

    const int sliceId = slice->sliceId();
    const int oldCh = m_daxSliceLastCh.value(sliceId, 0);
    if (oldCh == newCh) return;
    // Record every transition, including 0: the tracker mirrors the slice's
    // channel so a genuine off→on retoggle is seen as 0→N and re-acquires.
    m_daxSliceLastCh[sliceId] = newCh;

    if (newCh >= 1 && newCh <= 8)
        ps->acquireDaxChannel(newCh, PanadapterStream::DaxConsumer::Bridge);
    if (oldCh >= 1 && oldCh <= 8) {
        // The Bridge's hold is per-channel, not per-slice: only release when
        // no slice references the old channel anymore (a channel can hop
        // between slices, and the moves can arrive in either order).
        bool stillWanted = false;
        for (auto* s : m_radioModel.slices()) {
            if (s && s->daxChannel() == oldCh) { stillWanted = true; break; }
        }
        if (!stillWanted)
            ps->releaseDaxChannel(oldCh, PanadapterStream::DaxConsumer::Bridge);
    }
}

// (#3626's deferred-removal + revalidation and #2895's cross-consumer
// ownership guards were absorbed into PanadapterStream's refcounted DAX
// channel manager — grace-window removal at last-holder release, per-consumer
// holds instead of tciUsing/radeUsing peeking. #3305)
#endif

// registerMidiParams() lives in MainWindow_Controllers.cpp (#3351 Phase 1a).

// ─── WFM software demodulator ────────────────────────────────────────────────
// Relocated here from MainWindow.cpp (#3407 follow-up). Per-slice software FM
// demod activated by the RxApplet/VfoWidget WFM toggles (those connects stay in
// MainWindow.cpp beside the RADE ones). Same activate/deactivate-overlay shape
// as activateRADE/deactivateRADE above.

void MainWindow::activateWFM(int sliceId)
{
    if (m_wfmSliceId == sliceId) return;
    // WFM demodulates the pan's DAX IQ stream, which only a radio with a DAX
    // plane produces; on any other the demodulator starts on a stream nobody
    // feeds and its create command is dropped. The DAX panel holding the
    // button is hidden there, but refuse here too -- every entry point asks
    // the same question -- and say so instead of lighting a dead button.
    if (!m_radioModel.hasDaxStreams()) {
        qCWarning(lcDevices) << "WFM refused: this radio has no DAX IQ stream";
        showUnsupportedControlNotice();
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }
    deactivateWFM();

    m_wfmCooldown = true;
    QTimer::singleShot(1000, this, [this]{ m_wfmCooldown = false; });

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    auto resolveAudioDevice = [this]() -> QString {
        QString deviceId = WfmSettings::audioDeviceId().trimmed();
        if (!deviceId.isEmpty())
            return deviceId;
        WfmDeviceDialog dlg(this);
        if (dlg.exec() != QDialog::Accepted || dlg.selectedDeviceId().isEmpty())
            return {};   // user cancelled
        deviceId = dlg.selectedDeviceId();
        if (dlg.rememberChoice())
            WfmSettings::setAudioDeviceId(deviceId);
        return deviceId;
    };

    const QString audioDeviceId = resolveAudioDevice();
    if (audioDeviceId.isEmpty()) {
        m_wfmSliceId = -1;
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }

    m_wfmPrevFilterLo = s->filterLow();
    m_wfmPrevFilterHi = s->filterHigh();
    s->setFilterWidth(-WfmDemodulator::FILTER_HZ, WfmDemodulator::FILTER_HZ);
    m_wfmSliceId = sliceId;

    // Centre the pan (and with it the DAX IQ stream) on the slice — once.
    // requestPanCenter() updates the local model as it puts the command on the
    // wire, so offsets computed before the radio echoes the new centre are
    // already correct — and during a profile load it defers the write instead of
    // letting it be dropped, which would have left the DAX IQ stream centred
    // somewhere the client no longer believed it was (#4142).
    // Returns whether the pan is centred on the slice NOW — a deferred
    // recenter (profile-load hold) is a promise, not a fact, and the NCO
    // must not be programmed as if it already happened.
    auto centerPanAtSlice = [this, s]() -> bool {
        const QString panId = s->panId();
        if (panId.isEmpty()) return false;
        const double freq = s->frequency();
        auto* pan = m_radioModel.panadapter(panId);
        // Effective (pending-else-model) compare suppresses re-requesting a
        // recenter already deferred in flight; "centred now" is only true
        // when the MODEL (radio truth) agrees (#4142).
        if (pan && qFuzzyCompare(m_radioModel.effectivePanCenterMhz(panId), freq))
            return qFuzzyCompare(pan->centerMhz(), freq);
        return m_radioModel.requestPanCenter(panId, freq);
    };
    centerPanAtSlice();

    m_wfmDemod = new WfmDemodulator(this);
    connect(m_wfmDemod, &WfmDemodulator::commandReady,
            &m_radioModel, &RadioModel::sendCommand);
    m_wfmDemod->setVolume(static_cast<int>(s->audioGain()));
    connect(s, &SliceModel::audioGainChanged,
            m_wfmDemod, [demod = m_wfmDemod](float g) { demod->setVolume(static_cast<int>(g)); });
    m_wfmDemod->start(&m_radioModel.daxIqModel(), audioDeviceId, s->panId());
    if (!m_wfmDemod->isActive()) {
        WfmSettings::clearAudioDeviceId();
        delete m_wfmDemod;
        m_wfmDemod = nullptr;
        m_wfmSliceId = -1;
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }

    // Demod is live — reflect the real state onto both UI surfaces so the
    // surface that did NOT initiate (and any mode combo) tracks it too.
    reflectWfmButtons(true, sliceId);

    // SkyRoof policy: Doppler rides the demodulator's NCO while the pan (and
    // the DAX IQ centre) stays put — each retune is phase-continuous, so the
    // modem never unlocks and the pan is never yanked. Recentre only when the
    // slice would leave the usable IQ window (rare: at 70 cm the Doppler
    // swing is ±10 kHz vs a ±14.8 kHz window at 48 k).
    m_wfmFreqConn = connect(s, &SliceModel::frequencyChanged,
                            this, [this, s, centerPanAtSlice](double sliceFreqMhz) {
        if (!m_wfmDemod) return;
        auto* pan = m_radioModel.panadapter(s->panId());
        if (!pan) return;
        const float offsetHz = static_cast<float>(
            (sliceFreqMhz - pan->centerMhz()) * 1e6);
        if (qAbs(offsetHz) <= m_wfmDemod->maxFreqOffsetHz()) {
            m_wfmDemod->setFreqOffsetHz(offsetHz);
        } else if (centerPanAtSlice()) {
            m_wfmDemod->setFreqOffsetHz(0.0f);
        } else {
            // The recenter is deferred (profile-load hold) or could not be
            // dispatched — the DAX IQ stream is still centred where the radio
            // is. A zero offset here would tune the demod to the WRONG
            // frequency; keep best-effort audio at the clamped edge of the IQ
            // window instead. The deferred recenter self-heals at flush, and
            // the next frequencyChanged converges the offset. (#4142)
            const float maxOffsetHz = m_wfmDemod->maxFreqOffsetHz();
            m_wfmDemod->setFreqOffsetHz(
                std::clamp(offsetHz, -maxOffsetHz, maxOffsetHz));
        }
    });
}

// Always cleans up — the cooldown debounce lives in the wfmActivated
// handlers, NOT here, so activateWFM's switch-slice path can never leak a
// running demodulator (two demods writing to the same VAC device).
void MainWindow::deactivateWFM()
{
    if (m_wfmSliceId < 0) return;

    const int deactivatedSliceId = m_wfmSliceId;

    disconnect(m_wfmFreqConn);

    if (m_wfmDemod) {
        delete m_wfmDemod;
        m_wfmDemod = nullptr;
    }

    if (auto* s = m_radioModel.slice(m_wfmSliceId)) {
        if (m_wfmPrevFilterLo != 0 || m_wfmPrevFilterHi != 0)
            s->setFilterWidth(m_wfmPrevFilterLo, m_wfmPrevFilterHi);
    }

    m_wfmSliceId = -1;
    m_wfmPrevFilterLo = 0;
    m_wfmPrevFilterHi = 0;

    reflectWfmButtons(false, deactivatedSliceId);
}

// Mirror the real demod state onto the WFM toggle in the spectrum overlay DAX
// menu (the single WFM surface). It self-gates on its own slice, so passing the
// affected sliceId is enough; setWfmActive() blocks the button's signal, so this
// never loops back through the wfm handler.
void MainWindow::reflectWfmButtons(bool on, int sliceId)
{
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* menu = sw->overlayMenu())
            menu->setWfmActive(on, sliceId);
    }
}

void MainWindow::showPskReporterMapDialog()
{
    if (!m_pskReporterMapDialog) {
        auto* dlg = new PskReporterMapDialog(
            m_audio, &m_radioModel, m_propForecast, this);
        m_pskReporterMapDialog = dlg;
    }
    m_pskReporterMapDialog->show();
    m_pskReporterMapDialog->raise();
    m_pskReporterMapDialog->activateWindow();
}


// ── Client-side voice keyer (RFC #4214) ─────────────────────────────────────
//
// The DVK panel drives either the radio's DVK or LocalVoiceKeyer. Local
// recordings come from the PC-mic tap (never keys TX), preview on this
// computer's speakers, and go on the air through GeneratedAudioTransmitter.


void MainWindow::wireLocalVoiceKeyer()
{
    m_voiceKeyer = new VoiceKeyerController(m_radioModel, m_audio, m_outputRouter, this);

    // Preview is heard on its own: live RX leaves the sink for the duration,
    // exactly as QSO-recorder and PooDoo playback do (see their handlers).
    connect(m_voiceKeyer, &VoiceKeyerController::muteRxRequested, this, [this](bool mute) {
        setRxPlaybackMute(QStringLiteral("voice-keyer-preview"), mute);
    });

    // ANAN fork build 1243 (operator, 02.01: the Recorder's Listen went to
    // every output; it must follow the user's output choices and volumes,
    // with the receivers silent as on transmit). With an ANAN radio connected
    // the preview plays in the radio's receive-audio path (see
    // LocalWavPlayer::PcmRoute, Hl2Backend "anan.preview" / "anan.previewpcm");
    // otherwise on this computer's sound device as before.
    if (auto* player = m_voiceKeyer->previewPlayer()) {
        LocalWavPlayer::PcmRoute route;
        route.available = [this]() {
            return m_radioModel.isConnected() && m_radioModel.isAnanRadio();
        };
        route.hold = [this](bool on) {
            m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.preview"), 0,
                                                QVariant(on));
        };
        // Build 1244: the computer's copy after AetherRX (no receiver
        // processing on a transmit signal), the codec's from the backend.
        // Build 1247 (operator, 02.01: "now I hear the recording extremely
        // quietly"). The slot holds AudioEngine's TX output, which on ANAN is
        // BEFORE the MIC slider: the radio's modulator applies MIC gain
        // (Hl2TxDsp, up to +40 dB) to it, as to the live microphone, so on the
        // air it is at the operator's level. The Listen gets that same MIC
        // gain here (the current slider), with a soft knee instead of a hard
        // clip where the transmitter's ALC would limit.
        route.push = [this](const QByteArray& block) {
            const float g = static_cast<float>(
                hl2::micSliderToLinear(m_radioModel.transmitModel().micLevel()));
            QByteArray out(block);
            auto* d = reinterpret_cast<float*>(out.data());
            const int n = static_cast<int>(out.size() / static_cast<int>(sizeof(float)));
            constexpr float kKnee = 0.7f;
            for (int i = 0; i < n; ++i) {
                float v = d[i] * g;
                if (!std::isfinite(v)) {
                    d[i] = 0.0f;
                    continue;
                }
                const float a = std::abs(v);
                if (a > kKnee)
                    v = std::copysign(kKnee + (1.0f - kKnee) * std::tanh((a - kKnee) / (1.0f - kKnee)), v);
                d[i] = v;
            }
            if (m_audio)
                m_audio->pushPostChainPreview(out);
            m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.previewpcm"), 0,
                                                QVariant(out));
        };
        player->setPcmRoute(std::move(route));
    }
    // A transmission ends a Listen: the recording is not heard over the over.
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged, this, [this](bool tx) {
        if (!tx || !m_voiceKeyer)
            return;
        VoiceKeyer* k = m_voiceKeyer->localKeyer();
        if (k && k->status() == VoiceKeyer::Preview)
            k->previewStop(k->activeId());
    });

    // The controller decides which keyer is bound; the panel only follows it.
    connect(m_voiceKeyer, &VoiceKeyerController::boundKeyerChanged,
            this, [this](VoiceKeyer* keyer) {
        if (m_dvkPanel) {
            m_dvkPanel->setPendingSourceNotice(QString());   // the wait is over
            m_dvkPanel->setKeyer(keyer);
        }
    });

    connect(m_voiceKeyer, &VoiceKeyerController::voxHeldOffChanged, this, [this](bool held) {
        if (m_dvkPanel)
            m_dvkPanel->setVoxHeldOff(held);
    });

    // A source change made mid-operation is applied when that operation ends,
    // not refused — so the operator has to be told, or the panel silently keeps
    // driving the other keyer while the menu already shows the new choice.
    connect(m_voiceKeyer, &VoiceKeyerController::sourceChangeDeferred,
            this, [this](VoiceKeyerSource wanted) {
        if (!m_dvkPanel)
            return;
        m_dvkPanel->setPendingSourceNotice(
            QStringLiteral("%1 keyer when this ends")
                .arg(wanted == VoiceKeyerSource::Local ? QStringLiteral("Local")
                                                       : QStringLiteral("Radio")));
    });
}

VoiceKeyerSource MainWindow::voiceKeyerSource() const
{
    return m_voiceKeyer ? m_voiceKeyer->resolvedSource() : VoiceKeyerSource::Radio;
}

void MainWindow::applyVoiceKeyerSource()
{
    if (m_voiceKeyer)
        m_voiceKeyer->refreshBinding();
}

QPoint MainWindow::voiceKeyerSourceMenuAnchor() const
{
    if (m_dvkIndicator && m_dvkIndicator->isVisible())
        return m_dvkIndicator->mapToGlobal(QPoint(0, m_dvkIndicator->height()));
    return mapToGlobal(rect().center());
}

void MainWindow::showVoiceKeyerSourceMenu(const QPoint& globalPos)
{
    const VoiceKeyerSourceSetting setting = m_voiceKeyer->sourceSetting();
    const bool resolvedLocal = voiceKeyerSource() == VoiceKeyerSource::Local;

    QMenu menu(this);
    // The app-wide menu style sets one text colour for every item, which hides
    // Qt's own greying of a disabled one — restate it so an unavailable choice
    // reads as unavailable, not merely unresponsive.
    AetherSDR::ThemeManager::instance().applyStyleSheet(&menu,
        "QMenu::item:disabled, QMenu::item:disabled:checked "
        "{ color: {{color.button.foreground.disabled}}; }");
    auto* group = new QActionGroup(&menu);
    auto addChoice = [&](const QString& text, VoiceKeyerSourceSetting value) {
        QAction* a = menu.addAction(text);
        a->setCheckable(true);
        a->setChecked(setting == value);
        a->setData(static_cast<int>(value));
        group->addAction(a);
        return a;
    };
    addChoice(QStringLiteral("Automatic by radio licence (now: %1)")
                  .arg(resolvedLocal ? QStringLiteral("Local") : QStringLiteral("Radio")),
              VoiceKeyerSourceSetting::Auto);
    // The radio's own DVK can only be chosen when this radio has one and has
    // not said the entitlement is off; a disabled action cannot be triggered.
    const QString radioUnavailable = radioVoiceKeyerUnavailableReason(
        m_radioModel.hasVoiceKeyer(),
        m_radioModel.licenseFeatureSeen(kDvkLicenseFeature),
        m_radioModel.licenseFeatureEnabled(kDvkLicenseFeature),
        m_radioModel.dvkLicenseRefused());
    QAction* radioChoice = addChoice(
        radioUnavailable.isEmpty()
            ? QStringLiteral("Radio DVK — recordings on the radio")
            : QStringLiteral("Radio DVK — %1").arg(radioUnavailable),
        VoiceKeyerSourceSetting::Radio);
    radioChoice->setEnabled(radioUnavailable.isEmpty());
    addChoice(QStringLiteral("Local — recordings on this computer"), VoiceKeyerSourceSetting::Local);
    menu.addSeparator();
    QAction* openFolder = menu.addAction(QStringLiteral("Open Local Recordings Folder"));
    openFolder->setToolTip(m_voiceKeyer->recordingsDir());

    QAction* chosen = menu.exec(globalPos);
    if (!chosen)
        return;
    if (chosen == openFolder) {
        const QString dir = m_voiceKeyer->recordingsDir();
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        return;
    }
    m_voiceKeyer->setSourceSetting(static_cast<VoiceKeyerSourceSetting>(chosen->data().toInt()));
    updateKeyerAvailability();
}

} // namespace AetherSDR
