#include "RecApplet.h"

#include "core/ThemeManager.h"
#include "core/VoiceKeyerSettings.h"
#include "models/ModeVocabulary.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/VoiceKeyer.h"

#include <QAction>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

// The ROT / FM tiles' button, with the glyph larger.
const QString kGlyphButtonStyle = QStringLiteral(
    "QPushButton { background: {{color.toggle.background}}; "
    "border: 1px solid {{color.toggle.border}}; border-radius: 3px; "
    "padding: 0px; font-size: 13px; font-weight: bold; color: %1; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:disabled { color: {{color.toggle.foreground.disabled}}; "
    "background: {{color.toggle.background.disabled}}; "
    "border: 1px solid {{color.toggle.border.disabled}}; }"
    "QPushButton:checked { background-color: %2; color: {{color.text.primary}}; "
    "border: 1px solid %2; }");

const QString kNumStyle = QStringLiteral(
    "color: {{color.text.label}}; font-size: 10px; font-weight: bold;");
const QString kNameStyle = QStringLiteral(
    "color: {{color.text.primary}}; font-size: 10px;");
const QString kEmptyStyle = QStringLiteral(
    "color: {{color.text.disabled}}; font-size: 10px;");

// The usual glyphs: a dot records, a triangle plays, a square stops.
const QString kRecGlyph = QString(QChar(0x25CF));    // record
const QString kPlayGlyph = QString(QChar(0x25B6));   // play
const QString kStopGlyph = QString(QChar(0x25A0));   // stop

QString fmtSeconds(int ms)
{
    return QString::number(ms / 1000.0, 'f', 1) + QStringLiteral(" s");
}

void styleOnce(QWidget* w, const QString& css)
{
    if (w->property("recCss").toString() == css)
        return;
    w->setProperty("recCss", css);
    ThemeManager::instance().applyStyleSheet(w, css);
}

} // namespace

RecApplet::RecApplet(QWidget* parent) : QWidget(parent)
{
    buildUI();
    m_timer = new QTimer(this);
    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, &RecApplet::tick);
    m_timer->start();
    refresh();
}

void RecApplet::buildUI()
{
    auto& tm = ThemeManager::instance();
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 4);
    outer->setSpacing(4);
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(3);
    for (int i = 0; i < kSlots; ++i) {
        const int id = i + 1;
        auto* num = new QLabel(QString::number(id), this);
        num->setFixedWidth(14);
        num->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        tm.applyStyleSheet(num, kNumStyle);
        grid->addWidget(num, i, 0);

        auto* name = new QLabel(this);
        name->setContextMenuPolicy(Qt::CustomContextMenu);
        name->setMinimumWidth(60);
        name->setToolTip(QStringLiteral("Right-click: listen, rename, clear."));
        m_nameLbl[i] = name;
        grid->addWidget(name, i, 1);
        connect(name, &QLabel::customContextMenuRequested, this, [this, id, name](const QPoint& p) {
            slotMenu(id, name->mapToGlobal(p));
        });

        auto* rec = new QPushButton(kRecGlyph, this);
        rec->setCheckable(true);
        rec->setFixedSize(30, 22);
        rec->setToolTip(QStringLiteral("Record this slot from the microphone (press again to stop)."));
        tm.applyStyleSheet(rec, kGlyphButtonStyle.arg(QStringLiteral("{{color.accent.danger}}"),
                                                      QStringLiteral("{{color.accent.danger}}")));
        m_recBtn[i] = rec;
        grid->addWidget(rec, i, 2);
        connect(rec, &QPushButton::clicked, this, [this, id] { onRecClicked(id); });

        auto* play = new QPushButton(kPlayGlyph, this);
        play->setCheckable(true);
        play->setFixedSize(30, 22);
        play->setToolTip(QStringLiteral("Transmit this slot (press again to stop). Voice modes only."));
        tm.applyStyleSheet(play, kGlyphButtonStyle.arg(QStringLiteral("{{color.accent.success}}"),
                                                       QStringLiteral("{{color.toggle.success.background.checked}}")));
        m_playBtn[i] = play;
        grid->addWidget(play, i, 3);
        connect(play, &QPushButton::clicked, this, [this, id] { onPlayClicked(id); });
    }
    grid->setColumnStretch(1, 1);
    outer->addLayout(grid);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    outer->addWidget(m_status);
    outer->addStretch(1);
}

void RecApplet::setKeyer(VoiceKeyer* keyer)
{
    if (keyer == m_keyer)
        return;
    if (m_keyer)
        disconnect(m_keyer, nullptr, this, nullptr);
    m_keyer = keyer;
    if (m_keyer) {
        connect(m_keyer, &VoiceKeyer::statusChanged, this,
                [this](AetherSDR::VoiceKeyer::Status, int) {
            m_note.clear();
            refresh();
        });
        connect(m_keyer, &VoiceKeyer::recordingChanged, this, [this](int) { refresh(); });
        connect(m_keyer, &VoiceKeyer::recordingsLoaded, this, [this] { refresh(); });
        connect(m_keyer, &VoiceKeyer::admissionChanged, this, [this] { refresh(); });
        // Build 1245: how a Save as / Load went.
        connect(m_keyer, &VoiceKeyer::transferFinished, this, [this](bool ok, const QString& message) {
            setStatusText(message, !ok);
            refresh();
        });
        connect(m_keyer, &VoiceKeyer::commandFailed, this,
                [this](const QString& verb, int id, uint, const QString& message) {
            setStatusText(QStringLiteral("%1 %2: %3").arg(verb).arg(id).arg(message), true);
            refresh();
        });
    }
    refresh();
}

void RecApplet::setFeatureEnabled(bool on)
{
    m_featureOn = on;
    if (!on && m_keyer) {
        const int id = m_keyer->activeId();
        switch (m_keyer->status()) {
        case VoiceKeyer::Recording: m_keyer->recStop(id); break;
        case VoiceKeyer::Playback:  m_keyer->playbackStop(id); break;
        case VoiceKeyer::Preview:   m_keyer->previewStop(id); break;
        default: break;
        }
    }
    refresh();
}

int RecApplet::durationMs(int id) const
{
    if (!m_keyer)
        return 0;
    for (const VoiceKeyerRecording& r : m_keyer->recordings()) {
        if (r.id == id)
            return r.durationMs;
    }
    return 0;
}

QString RecApplet::slotName(int id) const
{
    if (!m_keyer)
        return QString();
    // The operator's own name only: the row number stands for the default.
    for (const VoiceKeyerRecording& r : m_keyer->recordings()) {
        if (r.id == id && !r.name.isEmpty() && r.name != m_keyer->defaultSlotName(id))
            return r.name;
    }
    return QString();
}

bool RecApplet::voiceModeNow() const
{
    if (!m_model || !m_model->isConnected())
        return false;
    SliceModel* tx = m_model->txSlice();
    return tx && isVoiceMode(tx->mode());
}

void RecApplet::onRecClicked(int id)
{
    if (!m_keyer) {
        refresh();
        return;
    }
    m_note.clear();
    if (m_keyer->status() == VoiceKeyer::Recording && m_keyer->activeId() == id) {
        m_keyer->recStop(id);
    } else if (durationMs(id) > 0) {
        // Build 1242: a filled slot is not recorded over -- clear it first.
        setStatusText(QStringLiteral("Slot %1 holds a recording: clear it first (right-click).").arg(id), true);
    } else if (m_keyer->canStartOperation()) {
        m_keyer->recStart(id);
    }
    refresh();
}

void RecApplet::onPlayClicked(int id)
{
    if (!m_keyer) {
        refresh();
        return;
    }
    m_note.clear();
    if (m_keyer->status() == VoiceKeyer::Playback && m_keyer->activeId() == id) {
        m_keyer->playbackStop(id);
    } else if (!voiceModeNow()) {
        setStatusText(QStringLiteral("Playing on the air works in voice modes only (SSB, AM, FM)."), true);
    } else if (m_keyer->canStartOperation() && durationMs(id) > 0) {
        m_keyer->playbackStart(id);
    }
    refresh();
}

void RecApplet::slotMenu(int id, const QPoint& globalPos)
{
    if (!m_keyer)
        return;
    const bool filled = durationMs(id) > 0;
    const bool previewing = m_keyer->status() == VoiceKeyer::Preview && m_keyer->activeId() == id;
    const bool idle = m_keyer->canStartOperation();
    QMenu menu(this);
    QAction* listen = menu.addAction(previewing ? QStringLiteral("Stop listening")
                                                : QStringLiteral("Listen (loudspeaker, not on the air)"));
    listen->setEnabled(previewing || (filled && idle));
    QAction* rename = menu.addAction(QStringLiteral("Rename..."));
    rename->setEnabled(idle);
    QAction* clear = menu.addAction(QStringLiteral("Clear recording (the name stays)"));
    clear->setEnabled(filled && idle);
    // Build 1245 (operator, 02.01): the slot's WAV to a file, or a file into
    // an empty slot (a filled one stays protected: clear it first).
    menu.addSeparator();
    QAction* saveAs = menu.addAction(QStringLiteral("Save as..."));
    saveAs->setEnabled(filled);
    QAction* load = menu.addAction(filled ? QStringLiteral("Load... (clear the slot first)")
                                          : QStringLiteral("Load..."));
    load->setEnabled(!filled && idle);
    QAction* chosen = menu.exec(globalPos);
    if (chosen == listen) {
        m_note.clear();
        if (previewing) {
            m_keyer->previewStop(id);
        } else {
            m_keyer->previewStart(id);
        }
    } else if (chosen == rename) {
        renameSlot(id);
    } else if (chosen == clear) {
        m_keyer->clear(id);
    } else if (chosen == saveAs) {
        saveSlotAs(id);
    } else if (chosen == load) {
        loadSlot(id);
    }
    refresh();
}

// Build 1246 (operator, 02.01: "the default folder must be the one our
// program writes the files to, or the user will not find it; do not remember,
// always open that folder"): Save as / Load always start in the recordings
// folder of the voice keyer (VoiceKeyerSettings::recordingsDir()).
QString RecApplet::recordingsFolder() const
{
    const QString d = VoiceKeyerSettings::recordingsDir();
    if (!d.isEmpty())
        QDir().mkpath(d);
    return (!d.isEmpty() && QDir(d).exists()) ? d : QDir::homePath();
}

void RecApplet::saveSlotAs(int id)
{
    if (!m_keyer || durationMs(id) <= 0)
        return;
    QString base = slotName(id);
    if (base.isEmpty())
        base = QStringLiteral("Recording %1").arg(id);
    // Characters Windows does not take in a file name.
    static const QString kBad = QStringLiteral("\\/:*?\"<>|");
    for (QChar& c : base)
        if (kBad.contains(c))
            c = QLatin1Char('_');
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Save slot %1 as").arg(id),
                                                QDir(recordingsFolder()).filePath(base + QStringLiteral(".wav")),
                                                QStringLiteral("WAV audio (*.wav)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive))
        path += QStringLiteral(".wav");
    m_keyer->exportWav(id, path);
}

void RecApplet::loadSlot(int id)
{
    if (!m_keyer || durationMs(id) > 0 || !m_keyer->canStartOperation())
        return;
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Load a WAV into slot %1").arg(id),
                                                      recordingsFolder(), QStringLiteral("WAV audio (*.wav);;All files (*)"));
    if (path.isEmpty())
        return;
    m_keyer->importWav(id, path);
}

void RecApplet::renameSlot(int id)
{
    if (!m_keyer)
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Slot name"),
                                               QStringLiteral("Name of slot %1").arg(id),
                                               QLineEdit::Normal, slotName(id), &ok);
    if (!ok)
        return;
    QString n = name.trimmed();
    const int maxBytes = m_keyer->maxNameBytes();
    while (maxBytes > 0 && n.toUtf8().size() > maxBytes)
        n.chop(1);
    m_keyer->setName(id, n);
}

void RecApplet::setStatusText(const QString& text, bool error)
{
    m_note = text;
    m_noteError = error;
}

void RecApplet::tick()
{
    // The running times, and the voice-mode gate that follows the
    // transmitting receiver.
    refresh();
}

void RecApplet::refresh()
{
    const bool haveKeyer = !m_keyer.isNull();
    const VoiceKeyer::Status s = haveKeyer ? m_keyer->status() : VoiceKeyer::Unknown;
    const int active = haveKeyer ? m_keyer->activeId() : -1;
    const bool idle = haveKeyer && m_keyer->canStartOperation();
    const bool voice = voiceModeNow();
    const int maxMs = haveKeyer ? m_keyer->maxRecordingMs() : 0;
    // The clock of the operation shown restarts whenever the keyer enters
    // one (from here, a hotkey or the DVK panel).
    if (static_cast<int>(s) != m_lastStatus || active != m_elapsedId) {
        m_lastStatus = static_cast<int>(s);
        m_elapsedId = active;
        if (s == VoiceKeyer::Recording || s == VoiceKeyer::Playback || s == VoiceKeyer::Preview)
            m_elapsed.start();
        else
            m_elapsed.invalidate();
    }
    for (int i = 0; i < kSlots; ++i) {
        const int id = i + 1;
        const int dur = durationMs(id);
        const bool recHere = s == VoiceKeyer::Recording && active == id;
        const bool playHere = s == VoiceKeyer::Playback && active == id;
        const bool prevHere = s == VoiceKeyer::Preview && active == id;
        QString text = dur > 0 ? fmtSeconds(dur) : QStringLiteral("empty");
        if (recHere && m_elapsed.isValid())
            text = QStringLiteral("REC %1 / %2").arg(fmtSeconds(int(m_elapsed.elapsed())), fmtSeconds(maxMs));
        else if (playHere && m_elapsed.isValid())
            text = QStringLiteral("TX %1 / %2").arg(fmtSeconds(int(m_elapsed.elapsed())), fmtSeconds(dur));
        else if (prevHere && m_elapsed.isValid())
            text = QStringLiteral("listening %1").arg(fmtSeconds(int(m_elapsed.elapsed())));
        const QString name = slotName(id);
        m_nameLbl[i]->setText(name.isEmpty() ? text : name + QStringLiteral("  ") + text);
        styleOnce(m_nameLbl[i], dur > 0 || recHere ? kNameStyle : kEmptyStyle);

        QPushButton* rec = m_recBtn[i];
        rec->setText(recHere ? kStopGlyph : kRecGlyph);
        rec->setChecked(recHere);
        // Build 1242 (operator, 02.01): a recording is protected -- the record
        // button stays off until the slot is cleared (the name stays).
        rec->setEnabled(m_featureOn && haveKeyer && (recHere || (idle && dur <= 0)));
        rec->setToolTip(dur > 0 && !recHere
            ? QStringLiteral("Slot holds a recording: clear it (right-click) to record again.")
            : QStringLiteral("Record this slot from the microphone (press again to stop)."));

        QPushButton* play = m_playBtn[i];
        play->setText(playHere ? kStopGlyph : kPlayGlyph);
        play->setChecked(playHere);
        play->setEnabled(m_featureOn && haveKeyer && (playHere || (idle && dur > 0 && voice)));
    }
    QString st;
    bool err = false;
    if (!m_note.isEmpty()) {
        st = m_note;
        err = m_noteError;
    } else if (!haveKeyer) {
        st = QStringLiteral("Recorder not ready.");
    } else if (s == VoiceKeyer::Recording) {
        st = QStringLiteral("Recording from the microphone -- press the square to stop.");
    } else if (s == VoiceKeyer::Playback) {
        st = QStringLiteral("On the air.");
    } else if (!m_model || !m_model->isConnected()) {
        st = QStringLiteral("No radio connected: recording works, playing needs the radio.");
    } else if (!voice) {
        st = QStringLiteral("Transmitting receiver not in a voice mode: playing is off.");
    }
    m_status->setText(st);
    styleOnce(m_status, err ? QStringLiteral("color: {{color.accent.danger}}; font-size: 10px; font-weight: bold;")
                            : QStringLiteral("color: {{color.text.label}}; font-size: 10px;"));
}

} // namespace AetherSDR
