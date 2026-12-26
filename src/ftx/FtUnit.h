// ANAN fork build 381: this file is MicronSDR's (N7DDC), taken as it is for the
// FTX mode of this program; the changes for it are marked "AetherSDR".
/*
 * FtUnit - FT8 / FT4 / WSPR (and JS8) receiving (decoding only): the receiver IQ -> the decoders
 * of WSJT-X (libftx.dll, FT_src/: FT8, FT4, WSPR - wsprd) and of JS8Call (libjs8.dll).
 *
 * The receiver IQ (48 kHz, centred on the dial frequency: the device tunes RX0 there; right = I,
 * left = Q) is taken from the audio thread into a ring. The worker thread of this class:
 *   - its own USB demodulator: 48 kHz -> 12 kHz complex, a complex band pass 100 .. 4000 Hz
 *     (the lower sideband out), the real part = the audio the decoders want (12 kHz);
 *     no AGC, NR, filter of the main receiver - their settings do not matter;
 *   - the audio into a buffer of the T/R period by UTC (FT8 15 s, FT4 7.5 s, WSPR 2 min from
 *     an even minute);
 *     the time of the samples from the wall clock of the audio blocks, smoothed, minus the
 *     time correction of the settings (the delay of the device and the audio path);
 *   - FT8, the early decode (as WSJT-X): at 11.8 s (nzhsym 41) the decoder runs on the audio so
 *     far - most of the stations are out about 2 s before the period ends (earlyDecoded());
 *     at 14.4 s the full decode (47, 50: the early ones subtracted, only the new ones out);
 *   - at the trigger point of the period the decoder runs (in this thread), the decodes
 *     go out with the signal decoded() (the ring holds 21 s: nothing is lost while a long
 *     WSPR decode runs). WSPR: wsprd wants a directory of its own (%USERPROFILE%/MicronSDR/
 *     wspr: hashtable.txt - the callsigns of the <hashed> messages, ALL_WSPR.TXT - all the
 *     decodes, as WSJT-X).
 * The level: the noise of the period is brought to about 34 dB (int16 rms 50), as WSJT-X
 * wants its input (about 30 dB).
 */
#ifndef FTUNIT_H
#define FTUNIT_H

#include <QThread>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QList>
#include <QPair>
#include <atomic>
#include <vector>

class FtUnit : public QThread
{
    Q_OBJECT
public:
    // FT8 / FT4 / WSPR (libftx), JS8 Normal / Fast / Turbo / Slow (libjs8: JS8Call, 100 + its submode)
    enum { FT8 = 8, FT4 = 4, JS8N = 100, JS8F = 101, JS8T = 102, JS8S = 104, WSPR = 120 };
    static bool isJs8(int mode) { return mode >= JS8N && mode <= JS8S; }
    struct Decode
    {
        int    snr;
        float  dt;
        float  freq;        // audio frequency, Hz
        QString msg;
        int    nap;         // 0, or the a-priori type
        float  qual;        // AP decodes: the quality (below 0.17: doubtful, '?' as WSJT-X)
        int    bits;        // JS8: the 3 frame bits (1 first, 2 last, 4 data); msg = the 12-char frame;
                            // WSPR: the drift (Hz in 2 min)
    };
    struct Settings
    {
        int     mode = FT8;
        int     depth = 3;          // 1 fast, 2 normal, 3 deep
        bool    ap = true;
        int     nfa = 200, nfb = 3500;
        int     nfqso = 1500;       // the RX frequency (Hz)
        QString mycall, hiscall, hisgrid;
        int     timeOffsetMs = 0;   // added to the time of the samples
        bool    autoTime = true;    // the time correction found by itself (the DT of the stations)
        qint64  dialHz = 0;         // WSPR: the dial frequency (the frequencies of the decodes)
        bool    early = true;       // the early decode: FT8 at 11.8 s (as WSJT-X, Normal / Deep), JS8 at 90 % of the signal
        // AetherSDR, build 1145: the decoder input of every period (FT8 / FT4 / WSPR) into
        // %USERPROFILE%/AetherSDR-FTX/save/yymmdd_hhmmss.wav (UTC of the period start)
        bool    saveWavs = false;
    };

    FtUnit(QObject *parent = 0);
    ~FtUnit();

    bool load();                    // libftx.dll
    bool loadJs8();                 // libjs8.dll
    QString error() const { return err; }
    QString errorJs8() const { return errJs8; }
    bool hasWspr() const { return fnWspr != 0; }     // libftx.dll 1.10 (with wspr_decode)
    bool hasEncoder() const { return fnEncode != 0; } // libftx.dll 1.20 (ftx_encode, wspr_encode)
    // AetherSDR, build 1151: the parts of the band decoded at the same time (copies of libftx)
    int decoderParts() const { return nParts; }
    // the transmitter: a message encoded in the worker thread (the library is not thread safe:
    // not while it decodes) -> encoded(); mode FT8 / FT4 / WSPR
    void requestEncode(int mode, const QString &msg);
    // JS8: the 79 tones of a frame (12 characters, the 3 frame bits) - js8_encode of libjs8.dll
    // (no state: any thread); false: no encoder or a bad frame
    bool hasJs8Encoder() const { return fnJs8Enc != 0; }
    bool js8Encode(int submode, int bits, const QString &frame, int *tones79) const;
    void setSettings(const Settings &s);
    Settings settings();
    // AetherSDR, build 1145: WAV files decoded in the worker thread, one between the live steps
    // (build 1159: in a thread of their own, with copies of libftx of their own),
    // in the order given, with the settings of now (FT8 or FT4) and as a period of the receiver:
    // the level to the same noise, the early decode (FT8, when on), the parts of the band (build 1151); 12 / 24 / 48 kHz,
    // 16 / 24 / 32-bit PCM or float, the first channel. The decodes are appended to outPath (text);
    // fileDecoded() for each file, fileBatchDone() at the end
    void requestFileDecode(const QStringList &files, const QString &outPath);
    void setActive(bool on);        // the worker runs, the audio thread fills the ring
    bool isActive() const { return active.load(); }

    // audio thread: the receiver IQ (left = Q, right = I), 48 kHz
    void iq(const float *l, const float *r, unsigned long n);
    // audio thread, after iq() in the same callback: the receiver audio (DSP output, before
    // the volume) of the same samples - decoded too, as a check of the own demodulator
    void audio(const float *a, unsigned long n);

    static int  periodMs(int mode)
    {
        switch(mode)
        {
            case FT8: case JS8N: return 15000;
            case FT4: return 7500;
            case JS8F: return 10000;
            case JS8T: return 6000;
            case JS8S: return 30000;
            case WSPR: return 120000;
            default: return 15000;
        }
    }
    // the decoding point of the period, ms (the decoder takes the samples up to it)
    static int triggerMs(int mode)
    {
        switch(mode)
        {
            case FT8: case JS8N: return 14400;
            case FT4: return 6100;
            case JS8F: return 9000;
            case JS8T: return 4800;
            case JS8S: return 27000;
            case WSPR: return 114000;
            default: return 14400;
        }
    }
    // the time in the period now, ms: the wall clock with the time corrections, as the samples
    // get it (the mode of the settings)
    int  phaseMs(qint64 nowMs) const;
    // a step of the receiver level (ATT) harmless now: the decoder is not running, or the
    // decoding point of the period has passed and the next period has not begun yet
    bool levelGap(qint64 nowMs) const;

    static const char *modeName(int mode)
    {
        switch(mode)
        {
            case FT8: return "FT8";
            case FT4: return "FT4";
            case JS8N: return "JS8";
            case JS8F: return "JS8 Fast";
            case JS8T: return "JS8 Turbo";
            case JS8S: return "JS8 Slow";
            case WSPR: return "WSPR";
            default: return "?";
        }
    }

    // the automatic time correction (ms, added as timeOffsetMs): the PC clock or the delays
    int   autoOffsetMs() const { return autoOff.load(); }
    int   autoGoodMs() const { return autoGood.load(); }    // the last one with decodes (to be saved)
    void  setAutoOffset(int ms) { autoSet.store(ms); }  // the saved one at the start
    bool  autoSearching() const { return searching.load(); }
    // AetherSDR, build 1148: the time correction of all the modes (one PC clock), shared by the FT
    // and JS8 windows: set by hand, Auto time correction on / off, the automatic one saved (ms).
    // GUI thread; timeCorrChanged() when the first two change
    int   manualTimeMs() const { return tcManual.load(); }
    bool  autoTimeOn() const { return tcAuto.load(); }
    void  setTimeCorr(int manualMs, bool autoOn);
    int   savedAutoMs() const { return tcSaved.load(); }
    void  setSavedAutoMs(int ms) { tcSaved.store(ms); }
    // the decoder input of the last period (the receiver IQ, before the level setting): the
    // noise in 3000 Hz (the median of the spectrum: the signals left out) and the peak, dBFS
    float levelDb() const { return level.load(); }
    float peakDb() const { return peak.load(); }
    int   gainDb() const { return gainDbNow.load(); }

    // the waterfall (FtWaterfall): the spectrum of the decoder audio (12 kHz, FFT 2048, Hann,
    // 4 FFTs half overlapped a line: 5.86 Hz, 0.34 s a line), the power of the bins in dB
    struct SpecLine
    {
        QVector<float> db;      // SPEC_BINS bins, 0 .. 6000 Hz
        qint64 tMs;             // the UTC time of its end (ms since the epoch)
    };
    static const int SPEC_FFT = 2048;
    static const int SPEC_BINS = SPEC_FFT / 2;
    static double specHz() { return 12000.0 / SPEC_FFT; }
    // AetherSDR, build 1066: the FTX and the JS8 waterfall take the same
    // lines -- the spectrum runs while either of them holds it (a count), not
    // as the last call said: the hidden JS8 one, resumed after a transmission,
    // switched it off under the FTX one ("the waterfall still stops"). GUI
    // thread; each waterfall holds it at most once (FtWaterfall::applyRun).
    void holdSpectrum(bool hold)
    {
        int n = specUsers.load() + (hold ? 1 : -1);
        if(n < 0)
            n = 0;
        specUsers.store(n);
        specOn.store(n > 0);
    }
    QVector<SpecLine> takeSpectrum();       // the lines since the last call (GUI thread)

signals:
    // the decodes of one period (the start of the period: ms since the epoch, UTC)
    void decoded(qint64 periodStartMs, int mode, QVector<FtUnit::Decode> list, int decodeMs);
    // FT8: the early decodes (11.8 s); decoded() of the same period then brings only the new ones
    void earlyDecoded(qint64 periodStartMs, int mode, QVector<FtUnit::Decode> list, int decodeMs);
    // AetherSDR, build 1146: FT8 / FT4, one decode as soon as the decoder finds it (early: of the
    // early decode); decoded() / earlyDecoded() still bring the whole list at the end of the call.
    // From the worker thread or a thread of a part of the band (build 1151)
    void decodeFound(qint64 periodStartMs, int mode, FtUnit::Decode d, bool early);
    void timeCorrChanged();             // AetherSDR, build 1148: setTimeCorr()
    void periodStarted(qint64 periodStartMs, int mode);
    // requestEncode(): the channel symbols (FT8 79, FT4 103, WSPR 162; empty: a bad message),
    // sent: the message as it will be decoded
    void encoded(int mode, QString msg, QVector<int> tones, QString sent);
    // AetherSDR, build 1145: requestFileDecode() -- one file (error: not decoded, why), then the batch
    void fileDecoded(QString file, int decodes, int earlyDecodes, int earlyMs, int fullMs, QString error);
    void fileBatchDone(QString outPath, int files, int decodes, int decodeMs);

protected:
    void run() override;

private:
    typedef int  (*FtxVersion)(void);
    typedef void (*FtxCallback)(void *, int, float, float, const char *, int, float);
    typedef int  (*FtxDecode)(int, const short *, int, int, int, int, int, int, int, int, int,
                              const char *, const char *, const char *, FtxCallback, void *);
    FtxDecode fnDecode;
    // AetherSDR, build 1151: the MTD (build 1133) is gone -- on the reference WAV it found 58 of
    // the 67 stations of the standard decoder and none of its own, and it was not faster. Instead
    // the standard decoder runs in parallel: copies of libftx (each with its own state, the
    // library is not thread safe), each decodes a part of the band nfa .. nfb (50 Hz of overlap,
    // a message found twice is kept once) in a thread of its own; fnPart[0] = fnDecode
    enum { MAX_PARTS = 4 };
    FtxDecode fnPart[MAX_PARTS] = { 0, 0, 0, 0 };
    int nParts = 1;
    struct BandJob
    {
        int mode = 0;
        const short *audio = nullptr;
        int n = 0;
        int nfa = 0, nfb = 0, nfqso = 0, depth = 0, ap = 0, nutc = 0;
        int nz = 0;
        int zs[2] = { 0, 0 };           // the nzhsym of the calls, in order (41; 47 + 50; 50)
        const char *my = nullptr, *his = nullptr, *grid = nullptr;
        void *ctx = nullptr;            // DecodeCtx
        // AetherSDR, build 1159: the copies to decode with (the WAV files); nullptr: fnPart
        const FtxDecode *fns = nullptr;
        int nfn = 0;
    };
    void loadParts(const QString &libPath);
    QString ftxLibPath;
    void decodeBands(const BandJob &j);
    void decodeBand(int k, int parts, const BandJob &j);
    typedef void (*WsprCallback)(void *, float, float, double, float, int, const char *);
    typedef int  (*WsprDecode)(const short *, int, double, const char *, int, int, int, WsprCallback, void *);
    WsprDecode fnWspr;
    typedef int (*FtxEncode)(int, const char *, int *, char *);
    typedef int (*WsprEncode)(const char *, unsigned char *);
    FtxEncode fnEncode = 0;
    // AetherSDR, build 1160: the copies made / found (next to the program first) and removed when old; their
    // encoders share the calls of the decodes (the hash tables, see shareCalls)
    int loadCopies(const QString &libPath, const char *tag, int first, int n, FtxDecode *out, FtxEncode *enc);
    static bool sameLibrary(const QString &a, const QString &b);
    void cleanCopies(const QString &libPath);
    void shareCalls(const QVector<Decode> &list, int from, const FtxEncode *enc, int n);
    FtxEncode fnPartEnc[MAX_PARTS] = { 0, 0, 0, 0 };
    FtxEncode fnFileEnc[MAX_PARTS] = { 0, 0, 0, 0 };    // the file thread only
    WsprEncode fnWsprEnc = 0;
    QMutex encMtx;
    QList<QPair<int, QString>> encQ;
    void doEncodes();
    // AetherSDR, build 1148: the time correction shared by the windows
    std::atomic<int> tcManual{0};
    std::atomic<bool> tcAuto{true};
    std::atomic<int> tcSaved{0};
    // AetherSDR, build 1145: requestFileDecode()
    QMutex fileMtx;
    QStringList fileQ;
    QString fileOut;
    int fileBatchFiles = 0, fileBatchDecodes = 0, fileBatchMs = 0;
    void doFileDecodes();
    // AetherSDR, build 1159: the files in a thread of their own, with copies of libftx of their own
    bool fileBusy = false;              // fileMtx
    QThread *fileThread = nullptr;      // fileMtx
    FtxDecode fnFile[MAX_PARTS] = { 0, 0, 0, 0 };   // the file thread only
    int nFile = 0;
    bool fileLibsTried = false;
    void fileLoop();
    static void onDecodeWspr(void *user, float snr, float dt, double freqMHz, float audioHz, int drift, const char *msg);
    QString err;
    typedef void (*Js8Callback)(void *, int, float, float, const char *, int, float, int);
    typedef int  (*Js8Decode)(int, const short *, int, int, int, int, int, Js8Callback, void *);
    Js8Decode fnJs8;
    typedef int  (*Js8Encode)(int, int, const char *, int *);
    Js8Encode fnJs8Enc = 0;
    QString errJs8;
    static void onDecodeJs8(void *user, int snr, float dt, float freq, const char *frame, int bits, float quality, int submode);

    QMutex mtx;
    Settings set;
    std::atomic<bool> active, quit;
    std::atomic<int> setSerial;

    // the ring (audio thread -> worker): 4 floats a sample: I, Q, the receiver audio, 0;
    // the worker reads up to wrDone (the blocks the audio of which is in too)
    std::vector<float> ring;
    size_t ringMask;
    std::atomic<size_t> wr, rd, wrDone;
    size_t blkStart;                        // audio thread: the last block of iq()
    unsigned long blkN;
    std::atomic<long long> stampSamples;    // samples written ...
    std::atomic<long long> stampMs;         // ... at this wall clock time (ms since the epoch)

    std::atomic<float> level, peak;
    std::atomic<int> gapMode { FT8 }, gapOffMs { 0 };   // phaseMs: the mode and the time offset ...
    std::atomic<bool> gapAuto { true };                 // ... of the settings
    std::atomic<int> autoOff { 0 }, autoSet { AUTO_NONE }, autoGood { 0 };
    std::atomic<bool> searching { false };
    static const int AUTO_NONE = -1000000;
    std::atomic<int> gainDbNow;

    std::atomic<bool> specOn { false };
    std::atomic<int> specUsers { 0 };   // AetherSDR, build 1066: the waterfalls holding it
    QMutex specMtx;
    QVector<SpecLine> specQ;
    void specLine(const QVector<float> &db, qint64 tMs);

    static void onDecode(void *user, int snr, float dt, float freq, const char *msg, int nap, float qual);
};

Q_DECLARE_METATYPE(FtUnit::Decode)
Q_DECLARE_METATYPE(QVector<FtUnit::Decode>)

#endif // FTUNIT_H
