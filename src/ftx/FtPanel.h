// ANAN fork build 381: this file is MicronSDR's (N7DDC), taken as it is for the
// FTX mode of this program; the changes for it are marked "AetherSDR".
/*
 * FtPanel - the window "MicronSDR FTX Decoder": the FT8 / FT4 / WSPR receiver (decoding only),
 * a window of its own while the FTX mode is on (button FTX of the bottom bar; closing the
 * window ends FTX); its place and size are kept:
 *   - the mode (FT8 / FT4 / WSPR), the band and the dial frequency (the standard frequencies,
 *     editable; WSPR: the WSPR dial frequencies, the signals at 1400 .. 1600 Hz);
 *   - UTC, the T/R period, DT of the stations heard, the input level;
 *   - Band activity: all the decodes (UTC, dB, DT, Hz, message, country, km, azimuth);
 *   - Stations: everybody heard (callsign, locator, country, distance, best / last SNR, ...);
 *   - the settings of the mode (callsign, locator, depth, AP, range, time correction, PSK
 *     Reporter with the antenna, FT8: the early decode at 11.8 s, the distances in km or
 *     miles); all saved in Options.ini (group FT).
 *   WSPR: 2 min periods (even minutes), the messages "CALL GRID dBm"; the column AP shows the
 *   drift (Hz); AP and the search range are not used; no PSK Reporter spots (WSPR spots
 *   belong to wsprnet.org).
 * Country, continent, zones: cty.dat (AD1C, next to the program).
 */
#ifndef FTPANEL_H
#define FTPANEL_H

#include <QWidget>
#include <QHash>
#include <functional>
#include <QSet>
#include <QDateTime>
#include <QPointer>
#include "FtUnit.h"
#include "FtTx.h"
#include "FtNet.h"
#include "FtxMapStation.h"
#include "FtUdp.h"

class QTableWidget;
class QSplitter;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QLineEdit;
class QSpinBox;
class QCheckBox;
class QGroupBox;
class QTimer;
class QButtonGroup;
class QGridLayout;
class QVBoxLayout;
class QSettings;
class QTableWidgetItem;
class PskReporter;
#include "FtWaterfall.h"
#include <QRegularExpressionValidator>
#include <QDebug>

// AetherSDR, build 392: the fields that take Latin letters only (calls, locators, messages).
// With the keyboard in the Russian layout every letter typed was Cyrillic, the validator
// refused it and the field took nothing, without a word (operator, 14.11: "I cannot make an
// entry in the call and locator fields"). A letter of the Russian layout is now taken as the
// Latin letter of the same key; what is refused after that is written to the log.
class FtLatinValidator : public QRegularExpressionValidator
{
public:
    FtLatinValidator(const QString &pattern, QObject *parent)
        : QRegularExpressionValidator(QRegularExpression(pattern), parent) {}
    static QString latin(const QString &s)
    {
        // the letters of the Russian layout, in the order of the keys Q W E R T Y ... (escapes: no
        // dependence on the source encoding)
        static const QString ru = QString::fromUtf16(u"\u0439\u0446\u0443\u043a\u0435\u043d\u0433\u0448\u0449\u0437\u0444\u044b\u0432\u0430\u043f\u0440\u043e\u043b\u0434\u044f\u0447\u0441\u043c\u0438\u0442\u044c");
        static const QString en = QStringLiteral("qwertyuiopasdfghjklzxcvbnm");
        QString out = s;
        for(QChar &c : out)
        {
            const int i = ru.indexOf(c.toLower());
            if(i >= 0)
                c = c.isUpper() ? en[i].toUpper() : en[i];
        }
        return out;
    }
    State validate(QString &input, int &pos) const override
    {
        input = latin(input);
        const State st = QRegularExpressionValidator::validate(input, pos);
        if(st == Invalid)
            qInfo().noquote() << "FT: input refused by the field" << (parent() ? parent()->objectName() : QString())
                              << ":" << input.toUtf8().toHex(' ');
        return st;
    }
};

class FtPanel : public QWidget
{
    Q_OBJECT
public:
    FtPanel(FtUnit *unit, QWidget *parent = 0);
    ~FtPanel();

    void loadSettings();
    void saveSettings();
    int  mode() const { return curMode; }
    // AetherSDR, build 1203: the RX / TX audio frequencies (Hz above the dial), for the Mini-Pan
    int  rxAudioHz() const { return rxFreq; }
    int  txAudioHz() const { return txFreq; }
    // AetherSDR, build 1165: the transmitter shared with the other receiver (FTX takes it for its
    // transmissions only; MainWindow)
    // (build 1166: defined in FtPanel.cpp -- QCheckBox is only declared here)
    bool shareTx() const;
    void setMode(int mode);             // FtUnit::FT8 / FT4 / WSPR
    qint64 dialHz() const { return dial; }
    void setDialShown(qint64 hz);       // the dial frequency the receiver is on
    // AetherSDR, build 390: the bands above the radio's own are listed when this says a
    // transverter carries their frequency (asked every time the list is filled)
    void setBandReach(std::function<bool(qint64)> f) { bandReach = std::move(f); fillBands(); }
    void start();                       // the FT mode on: tune, decode
    void stop();
    void showWindow(const QRect &mainGeom);     // shown (its place kept; the first time: next to the main window)
    void hideWindow();
    FtWaterfall *waterfall() const { return wf; }  // the main window puts it under its panorama
    // the transmitter: the main window plays its audio (audio thread) and keys MOX on pttRequest
    FtTx *txUnit() { return &ftx; }
    bool transmitting() const { return txOn; }
    int  txFreqHz() const { return txFreq; }
    int  rxFreqHz() const { return rxFreq; }
    // the transmission on: its period (UTC ms / the period) and its message (the remote mode: the
    // server makes the waveform and keys its transmitter at the time, micron-server "FTX transmit")
    qint64  txPeriodIdx() const { return txIdx; }
    QString txMessageNow() const { return txMsgNow; }
    void txAborted();                           // MOX released by hand (or refused): TX off, Enable TX off
    void setTxAllowed(bool on);                 // SDR-Micron (a receiver): Enable TX off and disabled
    void txNote(const QString &text);           // a word of the main window on the TX (shown)
    void notePower(double watts);               // the power meter while FTX transmits (the log)
    int waterfallHeight() const { return wfHeight; }
    // AetherSDR, build 409: the JS8 window's waterfall is shown with these
    bool waterfallOn() const;
    void waterfallRange(int &fromHz, int &toHz) const;
    void setWaterfallHeight(int h) { wfHeight = qBound(60, h, 2000); }
    // AetherSDR, build 1131: the map under the waterfall (gui/FtxMapView) -- the stations heard
    // on this band for the last maxAgeSec seconds, my place, a station called from the map
    QVector<FtxMapStation> mapStations(int maxAgeSec) const;
    bool mapHome(double &lat, double &lon, QString &label) const;
    void callStationByCall(const QString &call);
    bool milesShown() const;
    static const int PANEL_WIDTH = 600;         // (not used: both decoder windows are windows of their own)

signals:
    void tuneRequest(qint64 dialHz);    // the receiver to this dial frequency (USB)
    void modeChanged(int mode);
    void closed();                      // the window closed by the user: FTX off
    void pttRequest(bool on);           // the transmitter: MOX on / off
    void js8Requested();                // AetherSDR, build 406: the JS8 button
    void txRearmed();                   // the message changed just after the start (the same period)
    void txHalted();                    // Halt TX (the remote server: its transmission off now)
    void stationsChanged();             // AetherSDR, build 1131: the map to be drawn again
    void shareTxChanged(bool on);       // AetherSDR, build 1165: Share the transmitter

protected:
    void closeEvent(QCloseEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private slots:
    // AetherSDR, build 1146: partial -- one decode as soon as it is found (FtUnit::decodeFound): shown;
    // the counts, the status line, the auto sequence and the map at the end of the call
    void onDecoded(qint64 periodStartMs, int mode, QVector<FtUnit::Decode> list, int decodeMs, bool early = false,
                   bool partial = false);
    void onTick();
    void onBand(int index);
    void onFreqEdited();
    void applySettings();

private:
    struct Entity { QString name, cont; int cq, itu; double lat, lon; };
    struct Station
    {
        QString call, grid, country, cont;
        int bestSnr, lastSnr, count;
        double km, az;
        QDateTime last;
        bool cq;
        // AetherSDR, build 1131: for the map -- the band, the last message and its kind
        QString band, msg;
        QDateTime heardAt;             // when it was decoded (the clock: Clear)
        int freq = 0;
        bool toMe = false, fin = false;
    };
    QDateTime mapClearedAt;            // AetherSDR, build 1131: Clear empties the map too
    FtUnit *unit;
    PskReporter *psk;
    int curMode;
    qint64 dial;
    bool running;
    int rxFreq, txFreq;
    int autoSaved;                     // the automatic time correction saved (ms)

    QButtonGroup *bgMode;
    QComboBox *cbBand, *cbFreq;
    QLabel *lbUtc, *lbDt, *lbLevel, *lbStat, *lbRx, *lbPsk;
    QProgressBar *pbPeriod;
    QTableWidget *twAct;
    // AetherSDR, build 1175 (operator, 27.12): the Rx frequency window, as WSJT-X -- a table above
    // Band activity (the border between the two dragged by hand, kept), shown by a check box of
    // Settings: the decodes at the RX frequency (+-kRxWinHz), the messages to my call and my
    // transmissions; a double click calls as in Band activity. Not in WSPR.
    static const int kRxWinHz = 10;
    QTableWidget *twRx = nullptr;
    QSplitter *spAct = nullptr;
    QCheckBox *chbRxWin = nullptr;
    qint64 lastPeriodRx = 0;
    void rxWinUi();
    void addRxRow(int actRow, qint64 periodStartMs);
    void addPeriodLine(QTableWidget *t);
    // AetherSDR, build 1191 (operator, 28.12: "after a QSO it is hard to find the other stations
    // that called me -- the list scrolls fast; no sorting by CQ, DX, country, continent"): filters
    // of Band activity above it -- rows hidden, not removed. The row's kind (kActFlags: callable
    // CQ/73, to me, worked on this band) and its continent (kActCont) are kept on its message cell.
    static const int kActFlags = Qt::UserRole + 10;
    static const int kActCont = Qt::UserRole + 11;
    enum { ActCallable = 1, ActToMe = 2, ActWorked = 4 };
    QComboBox *cbActShow = nullptr, *cbActCont = nullptr;
    QCheckBox *chbActHideWorked = nullptr, *chbActDx = nullptr;
    QLineEdit *leActFind = nullptr;
    QWidget *actFilterBar = nullptr;
    bool actRowShown(int row, const QString &myCont) const;
    void applyActFilter();
    void syncRxColumns();
    bool colFitting = false;                   // the columns set by the program (not by hand)
    void fitColumns();
    void onColumnResized(int col, int oldSize, int newSize);
    QPushButton *pbSettings, *pbClear;
    QCheckBox *pbWf;                           // the waterfall shown (settings)
    QLabel *lbTx;
    QPointer<FtWaterfall> wf;
    // AetherSDR, build 428: 170 + one FT8 period (kWfFt8PeriodPx lines)
    static const int kWfFt8PeriodPx = 44;      // 15 s / (4 x 1024 / 12000 s a line) = 43.9
    int wfHeight = 170 + kWfFt8PeriodPx;
    QSpinBox *sbWf0, *sbWf1;
    void showWaterfall();
    void wfSettings();                         // the range, the search range, RX / TX, the mode
    QGroupBox *gbSet;
    QLineEdit *leCall, *leGrid, *leAnt, *leRig;
    QComboBox *cbDepth;
    QCheckBox *chbAp, *chbPsk, *chbAutoT, *chbEarly, *chbMiles;
    // AetherSDR, build 1151: the MTD check box and its threads (build 1133) are gone
    // AetherSDR, build 1145: the decoder input of every period into WAV files (off at every
    // start), and WAV files decoded as periods of the receiver (a reference to compare with)
    QCheckBox *chbSaveWav = nullptr;
    QCheckBox *chbShareTx = nullptr;    // AetherSDR, build 1165
    QPushButton *pbDecWav = nullptr;
    QString wavDir;
    void decodeWavFiles();
    QSet<QString> shownMsgs;           // the messages of the period shown (early + full: once)
    QSet<QString> streamedKeys;        // AetherSDR, build 1146: ... shown during the decoder call now
    int earlyCount = 0;                // the early decodes of msgsPeriod
    qint64 msgsPeriod = 0;             // the period of shownMsgs
    QString dist(double km) const;     // km or miles (the setting), "" for none
    void distUnitsUi();
    QSpinBox *sbFa, *sbFb, *sbOffset;
    // AetherSDR, build 1147: while Auto time correction is on, sbOffset is disabled and shows what
    // is applied now (by hand + auto). Build 1148: the values are the unit's (FtUnit::setTimeCorr),
    // one for all the modes and windows; syncTimeUi() when they change
    QString offsetTip;
    void offsetFieldUi();
    void syncTimeUi();
    QTimer *tick;

    // cty.dat
    QVector<Entity> ents;
    QHash<QString, int> pfx;           // prefix -> entity
    QHash<QString, int> exact;         // =CALL -> entity
    bool ctyLoaded;
    // AetherSDR, build 389: what the log holds, for the highlighting of the decodes (the rules of
    // JTDX, displaytext.cpp): the calls and the entities worked, at all and on a band ("CALL|20m").
    QSet<QString> wkCall, wkCallBand, wkEntBand;
    QSet<int> wkEnt;
    bool wkLoaded = false;
    void loadWorked();
    void addWorked(const QString &call, const QString &band);
    void loadCty();
    int  entityOf(const QString &call) const;

    // everybody heard (not shown): the locators of the stations for the PSK Reporter spots of the
    // messages without one
    QHash<QString, Station> stations;
    QList<double> dtHist;              // DT of the last decodes (average)
    qint64 lastPeriodShown;

    static const int BANDS = 16;               // AetherSDR, build 390: 11 of the radio + 5 of transverters
    static const int HF_BANDS = 11;            // (the bands the radio has itself: always listed)
    std::function<bool(qint64)> bandReach;     // a frequency beyond the radio: is there a transverter for it
    static const char *bandName[BANDS];
    static const qint64 defFreq[3][BANDS];     // FT8, FT4, WSPR (0 = none)
    qint64 freqs[3][BANDS];                    // the frequencies in use (edited ones saved)
    int    bandOf[3];                          // the band of each mode
    static int modeIndex(int mode) { return mode == FtUnit::FT8 ? 0 : mode == FtUnit::FT4 ? 1 : 2; }
    static QString modeKey(int mi) { return mi == 2 ? QString("W") : QString::number(mi); }   // Options.ini (2 was FT2)
    void modeUi();                             // WSPR: the controls it does not use off
    QByteArray winGeom;                        // the place of the window (Options.ini FT/WindowGeometry)
    void fillBands();
    void tuneBand();
    void addStation(const QString &call, const QString &grid, int snr, bool cq, const QDateTime &t,
                    const QString &band = QString(), const QString &msg = QString(), int freq = 0,
                    bool toMe = false, bool fin = false);
    // ---- the transmitter (FtPanelTx.cpp) ----
    FtTx ftx;
    QWidget *wTx;
    QLineEdit *leDx, *leDxGrid;
    QSpinBox *sbRpt;
    QPushButton *pbEnable, *pbHalt, *pbGen;
    QCheckBox *chbTx1st, *chbAutoSeq;
    // AetherSDR, build 1198 (operator, 28.12): "RX=TX" after Auto seq -- the receive and the
    // transmit audio frequency kept equal: whichever is moved, the other follows (syncRxTx, from
    // wfSettings, which every change of either goes through). Not in WSPR.
    QCheckBox *chbRxTx = nullptr;
    int lastSyncRx = -1, lastSyncTx = -1;
    void syncRxTx();
    QLabel *lbTxState, *lbDxLbl, *lbGridLbl, *lbRptLbl;
    QLineEdit *leTx[6];
    QPushButton *rbTx[6];
    QButtonGroup *bgTx;
    QCheckBox *chbHoldTx, *chbOff73;
    QSpinBox *sbWatchdog, *sbWsprPwr, *sbWsprPct;
    QTimer *txTick;
    bool txOn = false;
    qint64 txIdx = -1, lastTxIdx = -1;          // the period of the TX now / the last one (index)
    int txSent = -1;                            // the Tx message (0..5) sent last
    QString txMsgNow;                           // the text of the message on the air
    qint64 lastAction = 0;                      // the watchdog: the last action of the user (ms)
    QSet<qint64> txPeriodsMs;                   // the periods of my transmissions: not decoded
    struct Enc { QVector<int> tones; QString sent; };
    QHash<QString, Enc> encCache;
    QSet<QString> encPending;
    qint64 wsprDecidedIdx = -1;
    bool wsprTxThis = false;
    bool rr73Sent = false;                      // RR73 sent: the answer of the DX waited for
    // wsprnet.org, the log of the QSOs, QRZ.com (FtNet.h)
    WsprNet *wnet;
    QrzLog *qrz;
    QCheckBox *chbWsprNet;
    QLineEdit *leQrzKey;
    QPushButton *pbQrz;
    FtLog::Qso qso;                             // the QSO now (its call empty: none)
    bool qsoLogged = false;
    double qsoPowerW = 0;
    void startQso(const QString &call, const QString &grid);
    void logQso();
    void showToast(const QString &text);        // AetherSDR, 396
    QLabel *lbToast = nullptr;
    QTimer *toastTimer = nullptr;
    void qrzUi();
    void wsprSpots(qint64 periodStartMs, const QVector<FtUnit::Decode> &list);
    void buildTxUi(QVBoxLayout *v);
    void addTxSettings(QGridLayout *g, int row);
    void loadTxSettings(QSettings &st);
    void saveTxSettings(QSettings &st);
    void genMessages();
    void selectTx(int i);
    void onTxTick();
    void startTx(qint64 idx);
    void finishTx();
    void haltTx();
    void userAction();
    void onEncoded(int mode, QString msg, QVector<int> tones, QString sent);
    void autoSeq(qint64 periodStartMs, const QVector<FtUnit::Decode> &list, bool early);
    int  replyFor(const QStringList &w, bool &done) const;
    void callStation(int row, QTableWidget *t = nullptr);   // AetherSDR, build 1175: t (null: Band activity)
    void addTxRow(const QString &msg, qint64 periodStartMs);
    QString encKey(int mode, const QString &m) const { return QString::number(mode) + "|" + m; }
    QString currentTxMsg() const;
    bool encodedNow(const QString &msg, Enc &e);    // cached, else asked for (false)
    void txUi();
    std::vector<float> waveOf(const Enc &e) const;
    int  txStartOffMs() const { return curMode == FtUnit::WSPR ? 1000 : 500; }
    int  txLateMs() const { return curMode == FtUnit::WSPR ? 2000 : curMode == FtUnit::FT4 ? 1000 : 2000; }
    static QString rpt(int db);
    static QString strip(const QString &call) { QString c = call; return c.remove('<').remove('>'); }

    // ---- AetherSDR, build 1135: the UDP protocol of WSJT-X (FtUdp.h, FtPanelUdp.cpp) ----
    FtUdp *udp = nullptr;
    QCheckBox *chbUdp = nullptr, *chbUdpAccept = nullptr;
    QLineEdit *leUdpHost = nullptr;
    QSpinBox *sbUdpPort = nullptr;
    bool udpDecoding = false;           // Status "Decoding": from the end of a period to its decodes
    QString udpGridSaved;               // my locator of the settings while a Location of the server is used
    struct UdpDec
    {
        bool wspr = false;
        QTime time;
        int snr = 0;
        double dt = 0;
        quint32 df = 0;
        QString mode, msg;
        bool low = false;
        quint64 freqHz = 0;
        int drift = 0, dbm = 0;
        QString call, grid;
    };
    QList<UdpDec> udpDecs;              // the band activity as sent (Replay)
    struct UdpHl { QColor bg, fg; };
    QHash<QString, UdpHl> udpHl;        // Highlight Callsign of all the periods (not "last only")
    void buildUdpUi(QGridLayout *g, int row);
    void loadUdpSettings(QSettings &st);
    void saveUdpSettings(QSettings &st);
    void udpApply();                    // the settings -> FtUdp (and the status)
    void udpStatus(bool force = false);
    void udpDecoded(qint64 periodStartMs, int mode, const FtUnit::Decode &d, int row);
    void udpCleared();                  // Clear by hand: the server told
    void udpQsoLogged();
    void udpReply(QTime time, int snr, double dt, quint32 df, QString mode, QString message, bool low, quint8 mods);
    void udpHighlight(const QString &call, const QColor &bg, const QColor &fg, bool lastOnly);
    void udpHighlightCell(QTableWidgetItem *it, const QColor &bg, const QColor &fg);
    void udpHighlightRow(int row);      // the highlights kept, on a new row
    void udpLocation(const QString &loc);
    void udpFreeText(const QString &text, bool send);
    void udpConfigure(const QString &mode, quint32 rxDf, const QString &dxCall, const QString &dxGrid, bool generate);
    static QString udpModeName(int mode);   // "FT8", "FT4", "WSPR"
    static QString udpModeChar(int mode);   // the mode of a Decode: "~" FT8, "+" FT4 (as WSJT-X)

    static bool isCall(const QString &w);
    static bool isGrid4(const QString &w);
    static bool isGrid6(const QString &w);
    static bool gridToLatLon(const QString &g, double &lat, double &lon);
    static void distAz(double lat1, double lon1, double lat2, double lon2, double &km, double &az);
};

#endif // FTPANEL_H
