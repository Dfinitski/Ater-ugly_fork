#pragma once

// ANAN fork build 900 (operator, 29.11: "add to Appearance a checkbox
// Odyssey-3 FW Updater; when it is on, a widget for changing the radio's
// firmware appears. Here is the Python script that does it" --
// BootLoader_3.3.pyw, the Odyssey bootloader PC tool 3.3).
//
// The same protocol and the same procedure as that tool, as an applet:
//   * UDP port 50000; requests and replies are 32-byte headers: command (3
//     ASCII), serial number, page (big endian), zero fill, a tail at the end
//     of the 32 bytes, then 256 data bytes for WPD / RPD;
//   * MAC (connect / discover: MAC text, bootloader version and capability
//     bits), WIP (static IP, by unicast or -- bootloader 3.3 -- by broadcast
//     with the board's MAC), ERS (erase a 2 MB slot), WPD (write a page),
//     RPD (read a page back, 3.3), RES (reset);
//   * a bootloader older than 3.3 is driven in its legacy mode: one request
//     per page (two would toggle the request line twice), no read-back;
//   * all-0xFF pages are skipped, every page is read back when the
//     bootloader can, the whole erase + write + verify is tried twice;
//   * slot 0 (the bootloader itself) only with a Bootloader*.rbf file and
//     after a warning; slots 1-3 never take a Bootloader file.
// The network work runs in a thread of its own; the applet only shows it.

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSize>
#include <QString>
#include <QWidget>

#include <atomic>

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QThread;
class QUdpSocket;

namespace AetherSDR {

// One found board (Discover).
struct OdysseyBoard {
    QString    macText;
    QString    version;
    int        caps{0};
    QByteArray mac;   // 6 bytes
};

// The protocol, in the worker thread. Every public slot runs one job and
// ends with finished(job, ok, message).
class OdysseyFwWorker : public QObject {
    Q_OBJECT
public:
    explicit OdysseyFwWorker(QObject* parent = nullptr);
    ~OdysseyFwWorker() override;

    std::atomic<bool> cancel{false};

    void connectTo(const QString& ip);
    void discover();
    void writeIp(const QString& newIp);
    void writeIpBroadcast(const QByteArray& mac, const QString& newIp);
    void writeFirmware(int slot, const QByteArray& image, bool verify);
    void verifyFirmware(int slot, const QByteArray& image);
    void reset();

signals:
    void logLine(const QString& text);
    void status(const QString& text);
    void progress(int percent);
    void connected(const QString& macText, const QString& version, int caps);
    // One per board found by discover() (plain types: queued across threads).
    void boardFound(const QString& ip, const QString& macText, const QString& version,
                    int caps, const QByteArray& mac);
    void finished(const QString& job, bool ok, const QString& message);

private:
    void ensureSocket();
    quint8 nextSn();
    static QByteArray packet(const char* cmd, quint8 sn, int page,
                             const QByteArray& tail = {}, const QByteArray& data = {});
    void drain();
    // Throws on cancel; empty array on timeout.
    QByteArray waitReply(const char* cmd, quint8 sn, int page, int timeoutMs,
                         const QString& srcIp);
    QByteArray transact(const char* cmd, int page, const QByteArray& tail,
                        const QByteArray& data, int timeoutMs, int tries);
    void sendTo(const QByteArray& pkt, const QString& ip);
    double eraseSlot(int slot);
    void writePage(int page, const QByteArray& data);
    QByteArray readPage(int page);
    QString writeOnce(int slot, const QByteArray& image, bool verify);
    QString verifyRange(int slot, const QByteArray& image, int p0, int p1);
    static QStringList localIps();
    static QStringList broadcastTargets();

    QUdpSocket* m_sock{nullptr};
    QString     m_ip;
    int         m_caps{0};
    quint8      m_sn{0};
};

class OdysseyFwUpdaterApplet : public QWidget {
    Q_OBJECT
public:
    explicit OdysseyFwUpdaterApplet(QWidget* parent = nullptr);
    ~OdysseyFwUpdaterApplet() override;

    // Build 903: opens wide in its own window (the floating window sizes
    // itself to the content's hint on opening).
    QSize sizeHint() const override;

private:
    void setBusy(bool busy);
    void setConnected(bool on);
    void appendLog(const QString& text);
    bool validIp(const QString& s) const;
    bool loadImage(int slot, QByteArray* image);
    void onFinished(const QString& job, bool ok, const QString& message);

    QThread*         m_thread{nullptr};
    OdysseyFwWorker* m_worker{nullptr};
    bool             m_busy{false};
    bool             m_connected{false};
    bool             m_writeDone{false};   // build 903: a write just succeeded
    int              m_caps{0};
    QHash<QString, OdysseyBoard> m_found;

    QLineEdit*      m_ipEdit{nullptr};
    QPushButton*    m_connectBtn{nullptr};
    QPushButton*    m_discoverBtn{nullptr};
    QLabel*         m_info{nullptr};
    QLineEdit*      m_newIpEdit{nullptr};
    QPushButton*    m_writeIpBtn{nullptr};
    QButtonGroup*   m_slots{nullptr};
    QLineEdit*      m_fileEdit{nullptr};
    QPushButton*    m_browseBtn{nullptr};
    QCheckBox*      m_verifyCheck{nullptr};
    QPushButton*    m_writeBtn{nullptr};
    QPushButton*    m_verifyBtn{nullptr};
    QProgressBar*   m_progress{nullptr};
    QLabel*         m_status{nullptr};
    QPushButton*    m_cancelBtn{nullptr};
    QPushButton*    m_resetBtn{nullptr};
    QPlainTextEdit* m_log{nullptr};
};

} // namespace AetherSDR
