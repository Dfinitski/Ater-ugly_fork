#include "RttyKeyerPanel.h"

#include "ButtonStyles.h"
#include "core/AppSettings.h"
#include "core/RttyTx.h"
#include "core/ThemeManager.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <string>

namespace AetherSDR {

namespace {
const QString kSettingsKey = QStringLiteral("AnanRttyMacros");

struct DefaultMacro { const char* name; const char* text; };
// MMTTY's habit: a macro starts on a new line; \ at the end = back to receive.
const DefaultMacro kDefaults[RttyKeyerPanel::kMacroCount] = {
    {"CQ",   "\\nCQ CQ CQ DE %m %m %m\\nCQ CQ CQ DE %m %m %m PSE K\\n\\\\"},
    {"ANS",  "\\n%c %c DE %m %m %m KN\\n\\\\"},
    {"1ST",  "\\n%c DE %m\\nGM TNX FER CALL. UR RST %r %r\\n"},
    {"BTU",  "\\nBTU %c DE %m KN\\n\\\\"},
    {"73",   "\\nTNX FER QSO 73 %c DE %m SK\\n\\\\"},
    {"QRZ",  "\\nQRZ? DE %m KN\\n\\\\"},
    {"RPT",  "\\n%c UR %r %r %c DE %m KN\\n\\\\"},
    {"TU",   "\\nTU %c DE %m\\n\\\\"},
    {"RYRY", "\\nRYRYRYRYRYRYRYRYRYRY\\n\\\\"},
    {"", ""}, {"", ""}, {"", ""}
};

// The stored form keeps real newlines; the defaults above are written with
// escapes for readability.
QString unescapeDefault(const char* s)
{
    QString out;
    const QString in = QString::fromLatin1(s);
    for (int i = 0; i < in.size(); ++i) {
        if (in[i] == QLatin1Char('\\') && i + 1 < in.size()) {
            const QChar n = in[i + 1];
            if (n == QLatin1Char('n')) { out += QLatin1Char('\n'); ++i; continue; }
            if (n == QLatin1Char('\\')) { out += QLatin1Char('\\'); ++i; continue; }
        }
        out += in[i];
    }
    return out;
}
} // namespace

RttyKeyerPanel::RttyKeyerPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("rttyKeyer"));
    setFixedHeight(64);
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 2, 0, 0);
    vbox->setSpacing(2);

    m_text = new QPlainTextEdit;
    m_text->setObjectName(QStringLiteral("rttyTxText"));
    m_text->setAccessibleName(QStringLiteral("RTTY transmit text"));
    m_text->setUndoRedoEnabled(false);
    m_text->setAcceptDrops(false);
    m_text->setPlaceholderText(QStringLiteral("Type to transmit (sent with the next TX; Enter = new line, "
                                              "Backspace takes back what has not gone out)"));
    m_text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_text->setWordWrapMode(QTextOption::WrapAnywhere);
    m_text->setFixedHeight(36);
    ThemeManager::instance().applyStyleSheet(m_text,
        "QPlainTextEdit { background: {{color.background.1}}; color: {{color.text.primary}};"
        " border: 1px solid {{color.background.2}}; font-family: monospace; font-size: 12px; font-weight: bold; }");
    m_text->installEventFilter(this);
    vbox->addWidget(m_text);

    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(3);
    // Build 1129 (start-up window spy, 1128: "rttyMacro1..9 ... (no parent)",
    // shown at +685..790 ms, the windows flashing at start): this row was
    // added to the panel's layout only at its end, so its widgets had no
    // parent while updateMacroButtons() made the macro buttons visible -- a
    // visible parentless widget is a window of its own. The row goes into
    // the panel's layout first (same place, after the text), and the macro
    // buttons are the panel's children from their creation.
    vbox->addLayout(bar);

    m_txBtn = new QPushButton(QStringLiteral("TX"));
    m_txBtn->setCheckable(true);
    m_txBtn->setToolTip(QStringLiteral("Transmit on / off now (Pause). The buffer goes out, then LTRS idle."));
    ButtonStyles::apply(m_txBtn, "pan.decoder");
    bar->addWidget(m_txBtn);
    m_rxBtn = new QPushButton(QStringLiteral("RX"));
    m_rxBtn->setToolTip(QStringLiteral("Back to receive when the buffer has gone out (as \\ in a macro)"));
    ButtonStyles::apply(m_rxBtn, "pan.decoder");
    bar->addWidget(m_rxBtn);
    m_clrBtn = new QPushButton(QStringLiteral("CLR"));
    m_clrBtn->setToolTip(QStringLiteral("Clear the window and the text not yet sent"));
    ButtonStyles::apply(m_clrBtn, "pan.decoder");
    bar->addWidget(m_clrBtn);

    auto* callLbl = new QLabel(QStringLiteral("Call:"));
    ThemeManager::instance().applyStyleSheet(callLbl,
        "QLabel { color: {{color.text.label}}; font-size: 9px; background: transparent; }");
    bar->addWidget(callLbl);
    m_callEdit = new QLineEdit;
    m_callEdit->setObjectName(QStringLiteral("rttyKeyerCall"));
    m_callEdit->setToolTip(QStringLiteral("The other station's call: %c in the macros"));
    m_callEdit->setFixedWidth(78);
    m_callEdit->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9/]{0,16}")), m_callEdit));
    ThemeManager::instance().applyStyleSheet(m_callEdit,
        "QLineEdit { background: {{color.background.1}}; color: {{color.text.primary}};"
        " border: 1px solid {{color.background.2}}; font-size: 10px; padding: 0 2px; }");
    connect(m_callEdit, &QLineEdit::textEdited, this, [this](const QString& t) {
        const QString up = t.toUpper();
        if (up != t) {
            const int pos = m_callEdit->cursorPosition();
            m_callEdit->setText(up);
            m_callEdit->setCursorPosition(pos);
        }
    });
    bar->addWidget(m_callEdit);
    // ANAN fork build 1161 (a user: "RTTY works properly, but you have to
    // enter the entries into the log manually"): the QSO into the log (the
    // FTX window's ADIF log, the logger by WSJT-X UDP, QRZ.com) -- MainWindow.
    connect(m_callEdit, &QLineEdit::textChanged, this, [this](const QString& t) {
        m_callSetMs = t.trimmed().isEmpty() ? 0 : QDateTime::currentMSecsSinceEpoch();
    });
    auto* logBtn = new QPushButton(QStringLiteral("Log"));
    logBtn->setObjectName(QStringLiteral("rttyLogButton"));
    logBtn->setToolTip(QStringLiteral("The QSO with the Call into the log: the FTX window's ADIF log, the logger\n"
                                      "(WSJT-X UDP, as FT8) and QRZ.com (the settings of the FTX window)"));
    ButtonStyles::apply(logBtn, "pan.decoder");
    connect(logBtn, &QPushButton::clicked, this, [this] { emit logRequested(); });
    bar->addWidget(logBtn);

    loadMacros();
    for (int i = 0; i < kMacroCount; ++i) {
        m_macroBtns[i] = new QPushButton(this);
        m_macroBtns[i]->setObjectName(QStringLiteral("rttyMacro%1").arg(i + 1));
        ButtonStyles::apply(m_macroBtns[i], "pan.decoder");
        connect(m_macroBtns[i], &QPushButton::clicked, this, [this, i] { runMacro(i); });
        bar->addWidget(m_macroBtns[i]);
    }
    updateMacroButtons();

    bar->addStretch(1);
    // ANAN fork build 1141: the tuning scope (spectrum + XY) in a window.
    auto* scopeBtn = new QPushButton(QStringLiteral("Scope"));
    scopeBtn->setObjectName(QStringLiteral("rttyScopeButton"));
    scopeBtn->setToolTip(QStringLiteral("The tuning scope: the spectrum with the mark and space markers, and the XY scope"));
    ButtonStyles::apply(scopeBtn, "pan.decoder");
    connect(scopeBtn, &QPushButton::clicked, this, [this] { emit scopeRequested(); });
    bar->addWidget(scopeBtn);
    m_setupBtn = new QPushButton(QStringLiteral("Macros…"));
    m_setupBtn->setToolTip(QStringLiteral("Edit the F1..F12 macros and my call"));
    ButtonStyles::apply(m_setupBtn, "pan.decoder");
    bar->addWidget(m_setupBtn);

    connect(m_txBtn, &QPushButton::clicked, this, [this](bool on) {
        // The button shows the transmitter, not the click: setTransmitting().
        QSignalBlocker b(m_txBtn);
        m_txBtn->setChecked(m_transmitting);
        emit txRequested(on);
    });
    connect(m_rxBtn, &QPushButton::clicked, this, [this] { receiveAfterBuffer(); });
    connect(m_clrBtn, &QPushButton::clicked, this, [this] { clearAll(); });
    connect(m_setupBtn, &QPushButton::clicked, this, [this] { editMacros(); });

    m_sentBase = RttyTx::instance().sentCount();
    m_timer = new QTimer(this);
    m_timer->setInterval(50);
    connect(m_timer, &QTimer::timeout, this, [this] {
        refreshSent();
        if (RttyTx::instance().takeRxReached()) {
            m_rxPending = false;
            // The last character is out of the generator; give the modulator
            // and the radio's queue time to send it before the unkey.
            // Build 1137 (a user, 25.12: "a macro is sent once only; another
            // needs the transceiver disconnected and connected again"): the
            // unkey no longer waits for m_transmitting -- when this window
            // had not seen the key (the transmit model's state set without a
            // signal), the transmitter stayed keyed on mark and every later
            // text queued behind the RX point. Text typed or a macro pressed
            // since the RX point: the over goes on with it instead.
            QTimer::singleShot(250, this, [this] {
                RttyTx& tx = RttyTx::instance();
                if (tx.pending()) {
                    qInfo() << "RTTY keyer: text queued after the RX point -- the over goes on";
                    tx.resume();
                    return;
                }
                emit txRequested(false);
            });
        }
    });
    m_timer->start();
}

void RttyKeyerPanel::setTransmitting(bool on)
{
    if (on == m_transmitting)
        return;
    m_transmitting = on;
    QSignalBlocker b(m_txBtn);
    m_txBtn->setChecked(on);
    if (on) {
        ThemeManager::instance().applyStyleSheet(m_txBtn,
            "QPushButton { background: {{color.accent.danger}}; color: {{color.text.primary}};"
            " border: 1px solid {{color.accent.danger}}; border-radius: 2px; font-size: 9px;"
            " font-weight: bold; padding: 0 6px; }");
    } else {
        ButtonStyles::apply(m_txBtn, "pan.decoder");
    }
}

RttyKeyerPanel::~RttyKeyerPanel()
{
    for (const QPointer<QShortcut>& sc : std::as_const(m_shortcuts))
        delete sc.data();
}

void RttyKeyerPanel::attachShortcuts(QWidget* host)
{
    // F1..F12 as the CW keyer's, Pause = TX on / off, Esc = receive now. On
    // the main window (a shortcut whose widget is hidden does not fire, and
    // this panel is hidden with the RTTY pane). Created disabled; MainWindow
    // enables them while the transmitting receiver is in RTTY (no other
    // keyer's set is enabled then).
    if (!host || !m_shortcuts.isEmpty())
        return;
    for (int i = 0; i < kMacroCount; ++i) {
        auto* sc = new QShortcut(QKeySequence(Qt::Key_F1 + i), host);
        sc->setContext(Qt::ApplicationShortcut);
        sc->setEnabled(false);
        connect(sc, &QShortcut::activated, this, [this, i] { runMacro(i); });
        m_shortcuts.append(sc);
    }
    auto* pause = new QShortcut(QKeySequence(Qt::Key_Pause), host);
    pause->setContext(Qt::ApplicationShortcut);
    pause->setEnabled(false);
    connect(pause, &QShortcut::activated, this, [this] { emit txRequested(!m_transmitting); });
    m_shortcuts.append(pause);
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), host);
    esc->setContext(Qt::ApplicationShortcut);
    esc->setEnabled(false);
    connect(esc, &QShortcut::activated, this, [this] { receiveNow(); });
    m_shortcuts.append(esc);
}

void RttyKeyerPanel::setShortcutsEnabled(bool on)
{
    for (const QPointer<QShortcut>& sc : std::as_const(m_shortcuts))
        if (sc)
            sc->setEnabled(on);
}

void RttyKeyerPanel::setCall(const QString& call)
{
    m_callEdit->setText(call.toUpper());
}

QString RttyKeyerPanel::call() const
{
    return m_callEdit->text().trimmed().toUpper();
}

void RttyKeyerPanel::sendText(const QString& text)
{
    std::string bytes;
    QString shown;
    for (QChar qc : text) {
        if (qc == QLatin1Char('\r'))
            continue;
        const char c = qc.toUpper().toLatin1();
        if (c == '\0' || !RttyTx::sendable(c))
            continue;
        bytes.push_back(c);
        shown += QChar::fromLatin1(c);
    }
    if (bytes.empty())
        return;
    RttyTx::instance().push(bytes);
    QTextCursor cur(m_text->document());
    cur.movePosition(QTextCursor::End);
    cur.insertText(shown);
    m_text->setTextCursor(cur);
    m_text->ensureCursorVisible();
    m_shownSent = -1;
    refreshSent();
}

QString RttyKeyerPanel::myCall() const
{
    if (!m_myCall.isEmpty())
        return m_myCall;
    // As the FreeDV Reporter does (build 400): the FTX window's My call.
    const QSettings ftx(QDir::homePath() + QStringLiteral("/AetherSDR-FTX/Options.ini"), QSettings::IniFormat);
    // Build 1161: OUR ERROR (1109) -- the FTX window keeps it in its group
    // [FT]; "MyCall" alone was never there, so %m stayed empty unless typed
    // in the Macros dialog.
    return ftx.value(QStringLiteral("FT/MyCall")).toString().trimmed().toUpper();
}

QString RttyKeyerPanel::expandMacro(const QString& text) const
{
    QString out;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c == QLatin1Char('\\')) {
            out += QChar::fromLatin1(RttyTx::kRxMark);
            continue;
        }
        if (c == QLatin1Char('%') && i + 1 < text.size()) {
            const QChar k = text[i + 1].toLower();
            if (k == QLatin1Char('c')) { out += m_callEdit->text().toUpper(); ++i; continue; }
            if (k == QLatin1Char('m')) { out += myCall(); ++i; continue; }
            if (k == QLatin1Char('r')) { out += QStringLiteral("599"); ++i; continue; }
            if (k == QLatin1Char('t')) {
                out += QDateTime::currentDateTimeUtc().toString(QStringLiteral("HHmm"));
                ++i;
                continue;
            }
        }
        out += c;
    }
    return out;
}

void RttyKeyerPanel::runMacro(int index)
{
    if (index < 0 || index >= kMacroCount || m_macroTexts[index].isEmpty())
        return;
    const QString expanded = expandMacro(m_macroTexts[index]);
    QString chunk;
    for (QChar c : expanded) {
        if (c.toLatin1() == RttyTx::kRxMark) {
            sendText(chunk);
            chunk.clear();
            RttyTx::instance().push(std::string(1, RttyTx::kRxMark));
            m_rxPending = true;
            continue;
        }
        chunk += c;
    }
    sendText(chunk);
    if (!m_transmitting)
        emit txRequested(true);
}

void RttyKeyerPanel::receiveAfterBuffer()
{
    if (!m_transmitting || m_rxPending)
        return;
    RttyTx::instance().push(std::string(1, RttyTx::kRxMark));
    m_rxPending = true;
}

void RttyKeyerPanel::receiveNow()
{
    const int dropped = RttyTx::instance().clearPending();
    m_rxPending = false;
    if (dropped > 0) {
        QTextCursor cur(m_text->document());
        cur.movePosition(QTextCursor::End);
        cur.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor, dropped);
        cur.removeSelectedText();
    }
    m_shownSent = -1;
    refreshSent();
    if (m_transmitting)
        emit txRequested(false);
}

void RttyKeyerPanel::clearAll()
{
    RttyTx::instance().clearPending();
    m_rxPending = false;
    m_text->clear();
    m_sentBase = RttyTx::instance().sentCount();
    m_shownSent = -1;
}

void RttyKeyerPanel::refreshSent()
{
    const int len = std::max(0, m_text->document()->characterCount() - 1);
    const std::uint64_t sentAll = RttyTx::instance().sentCount();
    int sent = static_cast<int>(sentAll >= m_sentBase ? sentAll - m_sentBase : 0);
    sent = std::clamp(sent, 0, len);
    // A long window with everything sent starts afresh.
    if (len > 3000 && sent == len) {
        m_text->clear();
        m_sentBase = sentAll;
        m_shownSent = -1;
        return;
    }
    if (sent == m_shownSent)
        return;
    m_shownSent = sent;
    QList<QTextEdit::ExtraSelection> sels;
    if (sent > 0) {
        QTextEdit::ExtraSelection sel;
        sel.cursor = QTextCursor(m_text->document());
        sel.cursor.setPosition(0);
        sel.cursor.setPosition(sent, QTextCursor::KeepAnchor);
        sel.format.setForeground(ThemeManager::instance().color(m_text, QStringLiteral("color.accent")));
        sels.append(sel);
    }
    m_text->setExtraSelections(sels);
}

bool RttyKeyerPanel::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == m_text && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const int key = ke->key();
        if (key == Qt::Key_Escape) {
            receiveNow();
            return true;
        }
        if (key == Qt::Key_Pause) {
            emit txRequested(!m_transmitting);
            return true;
        }
        if (key == Qt::Key_Backspace) {
            if (RttyTx::instance().popBack()) {
                QTextCursor cur(m_text->document());
                cur.movePosition(QTextCursor::End);
                cur.deletePreviousChar();
                m_shownSent = -1;
                refreshSent();
            }
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            sendText(QStringLiteral("\n"));
            return true;
        }
        if (ke->matches(QKeySequence::Paste)) {
            sendText(QApplication::clipboard()->text());
            return true;
        }
        if (ke->matches(QKeySequence::Copy) || ke->matches(QKeySequence::SelectAll))
            return false;
        if (key == Qt::Key_Delete || ke->matches(QKeySequence::Cut) || ke->matches(QKeySequence::Undo))
            return true;
        const QString t = ke->text();
        if (!t.isEmpty() && !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))
            && t.at(0).isPrint()) {
            sendText(t);
            return true;
        }
        return false;   // navigation and the like: nothing changes
    }
    return QWidget::eventFilter(obj, event);
}

void RttyKeyerPanel::loadMacros()
{
    const QJsonObject o = QJsonDocument::fromJson(
        AppSettings::instance().value(kSettingsKey, QString()).toString().toUtf8()).object();
    m_myCall = o.value(QStringLiteral("myCall")).toString().trimmed().toUpper();
    const QJsonArray names = o.value(QStringLiteral("names")).toArray();
    const QJsonArray texts = o.value(QStringLiteral("texts")).toArray();
    const bool stored = !o.isEmpty();
    for (int i = 0; i < kMacroCount; ++i) {
        m_macroNames[i] = stored ? names.at(i).toString() : QString::fromLatin1(kDefaults[i].name);
        m_macroTexts[i] = stored ? texts.at(i).toString() : unescapeDefault(kDefaults[i].text);
    }
}

void RttyKeyerPanel::saveMacros()
{
    QJsonArray names, texts;
    for (int i = 0; i < kMacroCount; ++i) {
        names.append(m_macroNames[i]);
        texts.append(m_macroTexts[i]);
    }
    QJsonObject o;
    o.insert(QStringLiteral("myCall"), m_myCall);
    o.insert(QStringLiteral("names"), names);
    o.insert(QStringLiteral("texts"), texts);
    auto& st = AppSettings::instance();
    st.setValue(kSettingsKey, QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    st.save();
}

void RttyKeyerPanel::updateMacroButtons()
{
    for (int i = 0; i < kMacroCount; ++i) {
        QPushButton* b = m_macroBtns[i];
        if (!b)
            continue;
        const QString name = m_macroNames[i].isEmpty() ? QStringLiteral("F%1").arg(i + 1) : m_macroNames[i];
        b->setText(name);
        b->setToolTip(QStringLiteral("F%1: %2").arg(i + 1).arg(m_macroTexts[i].isEmpty()
                                                                 ? QStringLiteral("(empty)")
                                                                 : m_macroTexts[i].toHtmlEscaped()));
        b->setVisible(!m_macroTexts[i].isEmpty());
    }
}

void RttyKeyerPanel::editMacros()
{
    QDialog dlg(window());
    dlg.setWindowTitle(QStringLiteral("RTTY macros"));
    auto* vbox = new QVBoxLayout(&dlg);
    auto* top = new QHBoxLayout;
    top->addWidget(new QLabel(QStringLiteral("My call (%m):")));
    auto* my = new QLineEdit(m_myCall);
    my->setPlaceholderText(myCall().isEmpty() ? QStringLiteral("your call") : myCall());
    my->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9/]{0,16}")), my));
    top->addWidget(my);
    top->addStretch(1);
    vbox->addLayout(top);

    auto* gridHost = new QWidget;
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(3);
    grid->addWidget(new QLabel(QStringLiteral("Key")), 0, 0);
    grid->addWidget(new QLabel(QStringLiteral("Button")), 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("Text")), 0, 2);
    QLineEdit* nameEdits[kMacroCount]{};
    QPlainTextEdit* textEdits[kMacroCount]{};
    for (int i = 0; i < kMacroCount; ++i) {
        grid->addWidget(new QLabel(QStringLiteral("F%1").arg(i + 1)), i + 1, 0);
        nameEdits[i] = new QLineEdit(m_macroNames[i]);
        nameEdits[i]->setMaxLength(8);
        nameEdits[i]->setFixedWidth(70);
        grid->addWidget(nameEdits[i], i + 1, 1);
        textEdits[i] = new QPlainTextEdit(m_macroTexts[i]);
        textEdits[i]->setFixedHeight(44);
        textEdits[i]->setMinimumWidth(420);
        grid->addWidget(textEdits[i], i + 1, 2);
    }
    auto* scroll = new QScrollArea;
    scroll->setWidget(gridHost);
    scroll->setWidgetResizable(true);
    scroll->setMinimumHeight(360);
    vbox->addWidget(scroll, 1);

    auto* legend = new QLabel(QStringLiteral(
        "%c the other station's call (the Call field)   %m my call   %r 599   %t UTC hhmm\n"
        "\\ back to receive when everything before it has gone out   a new line = CR LF\n"
        "A macro switches transmit on. Letters are sent upper case; characters ITA2 has not are left out."));
    legend->setWordWrap(true);
    vbox->addWidget(legend);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vbox->addWidget(buttons);
    dlg.resize(620, 560);
    if (dlg.exec() != QDialog::Accepted)
        return;
    m_myCall = my->text().trimmed().toUpper();
    for (int i = 0; i < kMacroCount; ++i) {
        m_macroNames[i] = nameEdits[i]->text().trimmed();
        m_macroTexts[i] = textEdits[i]->toPlainText();
    }
    saveMacros();
    updateMacroButtons();
}

} // namespace AetherSDR
