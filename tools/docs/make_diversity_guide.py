#!/usr/bin/env python3
# ANAN fork, release 1203 (Passband Auto: build 1205; release 1216: the DIV button;
# release 1229: the null across the whole span, build 1217): the Diversity guide (English and Russian) as PDF.
# Usage: python3 make_diversity_guide.py <out_dir>
# Needs reportlab and the DejaVu Sans fonts (Cyrillic).

import os
import sys

from reportlab.lib import colors
from reportlab.lib.enums import TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.graphics.shapes import Drawing, Line, Rect, String, Circle, PolyLine
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (KeepTogether, ListFlowable, ListItem, PageBreak, Paragraph,
                                SimpleDocTemplate, Spacer, Table, TableStyle)

FONT_DIR = "/usr/share/fonts/truetype/dejavu"
pdfmetrics.registerFont(TTFont("DV", os.path.join(FONT_DIR, "DejaVuSans.ttf")))
pdfmetrics.registerFont(TTFont("DV-B", os.path.join(FONT_DIR, "DejaVuSans-Bold.ttf")))
pdfmetrics.registerFont(TTFont("DV-I", os.path.join(FONT_DIR, "DejaVuSans-Oblique.ttf")))
pdfmetrics.registerFont(TTFont("DVM", os.path.join(FONT_DIR, "DejaVuSansMono.ttf")))
pdfmetrics.registerFontFamily("DV", normal="DV", bold="DV-B", italic="DV-I", boldItalic="DV-B")

ACCENT = colors.HexColor("#0b5d8f")
BODY = ParagraphStyle("body", fontName="DV", fontSize=10.5, leading=14.5, spaceAfter=5)
SMALL = ParagraphStyle("small", parent=BODY, fontSize=9, leading=12)
CELL = ParagraphStyle("cell", parent=BODY, fontSize=9.5, leading=12.5, spaceAfter=0)
CELLB = ParagraphStyle("cellb", parent=CELL, fontName="DV-B")
H1 = ParagraphStyle("h1", fontName="DV-B", fontSize=20, leading=25, textColor=ACCENT, spaceAfter=4)
SUB = ParagraphStyle("sub", fontName="DV", fontSize=11, leading=15, textColor=colors.HexColor("#555555"),
                     spaceAfter=14)
H2 = ParagraphStyle("h2", fontName="DV-B", fontSize=13.5, leading=18, textColor=ACCENT, spaceBefore=10,
                    spaceAfter=5)
NOTE = ParagraphStyle("note", parent=BODY, backColor=colors.HexColor("#fff4e0"),
                      borderColor=colors.HexColor("#e0a040"), borderWidth=0.6, borderPadding=6,
                      spaceBefore=6, spaceAfter=10)
CAP = ParagraphStyle("cap", parent=SMALL, alignment=TA_CENTER, textColor=colors.HexColor("#555555"))


def bullets(items):
    return ListFlowable([ListItem(Paragraph(t, BODY), leftIndent=12) for t in items],
                        bulletType="bullet", bulletFontName="DV", bulletFontSize=8, leftIndent=12,
                        start="•")


def numbered(items):
    return ListFlowable([ListItem(Paragraph(t, BODY), leftIndent=14) for t in items],
                        bulletType="1", bulletFontName="DV", leftIndent=14)


def table(rows, widths, header=True):
    data = [[Paragraph(c, CELLB if (header and r == 0) or col == 0 else CELL) for col, c in enumerate(row)]
            for r, row in enumerate(rows)]
    t = Table(data, colWidths=widths, repeatRows=1 if header else 0)
    style = [("GRID", (0, 0), (-1, -1), 0.4, colors.HexColor("#b0b8c0")),
             ("VALIGN", (0, 0), (-1, -1), "TOP"),
             ("LEFTPADDING", (0, 0), (-1, -1), 4), ("RIGHTPADDING", (0, 0), (-1, -1), 4),
             ("TOPPADDING", (0, 0), (-1, -1), 3), ("BOTTOMPADDING", (0, 0), (-1, -1), 3)]
    if header:
        style.append(("BACKGROUND", (0, 0), (-1, 0), colors.HexColor("#e6eef5")))
    t.setStyle(TableStyle(style))
    return t


def setup_drawing(t):
    """The noise antenna, the main antenna and the radio's two inputs."""
    d = Drawing(170 * mm, 56 * mm)
    grey = colors.HexColor("#40505c")
    blue = colors.HexColor("#1d6fa5")
    red = colors.HexColor("#c04040")
    # main antenna (left)
    d.add(PolyLine([20 * mm, 40 * mm, 20 * mm, 50 * mm], strokeColor=grey, strokeWidth=1.4))
    d.add(PolyLine([13 * mm, 50 * mm, 27 * mm, 50 * mm], strokeColor=grey, strokeWidth=1.4))
    d.add(String(20 * mm, 52.5 * mm, t["main_ant"], fontName="DV", fontSize=8, textAnchor="middle"))
    # noise source (top middle-right) with waves towards the noise antenna
    d.add(Rect(98 * mm, 42 * mm, 34 * mm, 9 * mm, fillColor=colors.HexColor("#fde2e2"), strokeColor=red))
    d.add(String(115 * mm, 45 * mm, t["noise_src"], fontName="DV", fontSize=7.5, textAnchor="middle"))
    for k in range(3):
        x = (134 + k * 2.6) * mm
        d.add(Line(x, 48 * mm, x + 1.4 * mm, 45 * mm, strokeColor=red))
    # noise antenna (right)
    d.add(PolyLine([148 * mm, 40 * mm, 148 * mm, 49 * mm], strokeColor=grey, strokeWidth=1.4))
    d.add(Circle(148 * mm, 50.6 * mm, 1.6 * mm, fillColor=None, strokeColor=grey))
    d.add(String(148 * mm, 54 * mm, t["noise_ant"], fontName="DV", fontSize=8, textAnchor="middle"))
    # radio (bottom)
    d.add(Rect(45 * mm, 3 * mm, 82 * mm, 22 * mm, fillColor=colors.HexColor("#e6eef5"), strokeColor=grey))
    d.add(String(86 * mm, 17 * mm, t["radio"], fontName="DV-B", fontSize=9, textAnchor="middle"))
    d.add(String(65 * mm, 7 * mm, t["in1"], fontName="DV", fontSize=7, textAnchor="middle"))
    d.add(String(107 * mm, 7 * mm, t["in2"], fontName="DV", fontSize=7, textAnchor="middle"))
    # cables
    d.add(PolyLine([20 * mm, 40 * mm, 20 * mm, 32 * mm, 65 * mm, 32 * mm, 65 * mm, 25 * mm],
                   strokeColor=blue, strokeWidth=1.2))
    d.add(PolyLine([148 * mm, 40 * mm, 148 * mm, 32 * mm, 107 * mm, 32 * mm, 107 * mm, 25 * mm],
                   strokeColor=red, strokeWidth=1.2))
    return d


def build(lang, out):
    t = TEXT[lang]
    doc = SimpleDocTemplate(out, pagesize=A4, leftMargin=20 * mm, rightMargin=20 * mm,
                            topMargin=18 * mm, bottomMargin=18 * mm, title=t["title"],
                            author="Ater-ugly_fork", subject=t["subtitle"])

    def footer(canvas, d):
        canvas.saveState()
        canvas.setFont("DV", 8)
        canvas.setFillColor(colors.HexColor("#777777"))
        canvas.drawString(20 * mm, 10 * mm, t["footer"])
        canvas.drawRightString(A4[0] - 20 * mm, 10 * mm, str(d.page))
        canvas.restoreState()

    s = [Paragraph(t["title"], H1), Paragraph(t["subtitle"], SUB), Paragraph(t["untested"], NOTE)]
    for kind, content in t["body"]:
        if kind == "h":
            s.append(Paragraph(content, H2))
        elif kind == "p":
            s.append(Paragraph(content, BODY))
        elif kind == "b":
            s.append(bullets(content))
        elif kind == "n":
            s.append(numbered(content))
        elif kind == "note":
            s.append(Paragraph(content, NOTE))
        elif kind == "t":
            rows, widths = content
            s.append(table(rows, [w * mm for w in widths]))
            s.append(Spacer(1, 6))
        elif kind == "fig":
            s.append(KeepTogether([setup_drawing(t["fig"]), Paragraph(content, CAP), Spacer(1, 6)]))
        elif kind == "pb":
            s.append(PageBreak())
    doc.build(s, onFirstPage=footer, onLaterPages=footer)


TEXT = {
    "en": {
        "title": "Diversity — cancelling local noise",
        "subtitle": "Ater-ugly_fork build 1229 (AetherSDR for ANAN) · the Div applet and the Div View window",
        "footer": "Ater-ugly_fork · Diversity guide · build 1205",
        "untested": "<b>New in builds 1184–1205, not yet confirmed on a radio.</b> Please report what you "
                    "see (with the log, see the last section).",
        "fig": {"main_ant": "main antenna", "noise_src": "noise source", "noise_ant": "noise antenna",
                "radio": "ANAN (two ADCs)", "in1": "RX1 antennas (ADC1)", "in2": "RX2 input (ADC2)"},
        "body": [
            ("h", "1. What it does"),
            ("p", "Receiver A (RX1) is made from a mix of the radio's two ADCs, both tuned to RX1's frequency. "
                  "The second ADC listens to a <b>noise antenna</b> that hears the local interference strongly "
                  "and distant stations weakly. Its signal is turned in phase and scaled so that, added to the "
                  "main antenna's, the interference cancels while the wanted station stays. The gain and phase "
                  "are set by hand or found and followed automatically by the adaptive null estimator of "
                  "WDSP 2.2.0 (Warren Pratt, NR0V). Everything downstream — audio, panadapter, FTX — uses the mix."),
            ("h", "2. Requirements"),
            ("b", ["An ANAN with <b>two ADCs</b>: ANAN-100D, 200D, 7000DLE, 8000DLE, Orion MkII (Protocol 2 or 1), "
                   "ANAN-G2 / G2-1K (Protocol 2).",
                   "<b>Protocol 2:</b> on receivers 1 and 2. On boards where receivers 3 / 4 use the same DDCs, "
                   "close them (the applet tells you). While PureSignal transmits, diversity waits (WAIT) and "
                   "resumes after the transmission.",
                   "<b>Protocol 1:</b> not together with receiver 3 (it uses the same DDC). PureSignal does not "
                   "interrupt it. The two DDCs are not synchronised by a command there: after a retune their "
                   "relative phase may move — AUTO follows, a manual setting may need a touch.",
                   "Only receiver A (RX1) is mixed; other receivers are unchanged."]),
            ("h", "3. The noise antenna"),
            ("fig", "Main antenna on RX1's input, noise antenna on the RX2 input (the second ADC)."),
            ("b", ["A short wire, a 1–3 m whip or a small loop is enough. Put it <b>close to the noise source</b> "
                   "(the house, a switching supply, a power line, a neighbour's inverter) and away from the main "
                   "antenna.",
                   "Connect it with coax to the <b>RX2 input</b> (second ADC) on the rear panel.",
                   "<b>Transmit safety:</b> a noise antenna close to the transmitting antenna can put a dangerous "
                   "level into the RX2 input while you transmit. Keep them apart or fit a limiter."]),
            ("h", "4. The Div applet"),
            ("p", "Open it with the <b>DIV</b> button on the applet bar."),
            ("t", ([["Control", "What it does"],
                    ["DIV", "Diversity on / off."],
                    ["AUTO", "The estimator finds the gain and phase itself and keeps them current. Off: Gain / Phase by hand."],
                    ["Wideband / Passband / Passband Auto", "Wideband: noise across the band (switching supplies, power "
                                            "lines), measured beside the passband — nothing to press. Passband: "
                                            "interference only inside the passband (an inverter's warble) — needs "
                                            "Acquire. Passband Auto: the same interference, found by itself — a neural "
                                            "network keeps the wanted station out of the estimate (section 6)."],
                    ["Acquire", "Passband mode: press it in a pause, while only the interference is heard. "
                                "Passband Auto: starts the search afresh (seldom needed)."],
                    ["Lamp and state", "What the estimator does now (table in section 9); the text shows the depth in dB."],
                    ["Gain / Phase", "The noise antenna's gain (−40 … +20 dB) and phase (±180°). By hand with AUTO off; "
                                     "with AUTO on they show the estimator's values."],
                    ["Hear: Main / Aux / Mix", "Listen to the main antenna alone, the noise antenna alone, or the mix. "
                                               "The null is heard only in Mix."],
                    ["Ref: ADC1 / ADC2", "The reference antenna, kept as it is; the other one is turned and scaled. "
                                         "ADC1: RX1's antennas; ADC2: the RX2 input."],
                    ["Div View...", "Opens the Diversity window (section 8)."]], [45, 125])),
            ("h", "5. Quick start — broadband noise"),
            ("n", ["Press <b>DIV</b>.",
                   "With <b>Hear</b>, compare <b>Main</b> and <b>Aux</b>: the noise should be at least as loud on Aux "
                   "as on Main. Then go back to <b>Mix</b>.",
                   "Choose <b>Wideband</b> and switch <b>AUTO</b> on.",
                   "The lamp shows <b>NULLING</b> with the depth in dB. <b>NO NOISE</b> means no local noise is seen "
                   "and the main antenna passes as it is."]),
            ("p", "In Wideband the null holds across the whole panadapter, not only around the receive frequency: "
                  "the estimator measures how the needed correction changes across the band (the delay between the "
                  "two antennas' paths and the difference of their filters), and the mixer applies it at every "
                  "frequency. Interference at the panadapter's edges goes as deep as at its centre."),
            ("h", "6. Interference inside the passband"),
            ("n", ["Choose <b>Passband</b>, AUTO on.",
                   "In a pause, while only the interference is heard (no wanted station), press <b>Acquire</b>.",
                   "The lamp goes to <b>NULLING</b>, then <b>HOLDING</b>: the null is held.",
                   "If it shows <b>ACQUIRE?</b>, press Acquire again in a pause."]),
            ("p", "<b>Passband Auto</b> needs no Acquire. The estimator demodulates the main antenna's passband as "
                  "a receiver would and runs a neural noise-reduction network (NNR) over it: each frequency adds to "
                  "the estimate only while the network judges it free of the wanted signal. So it learns in the "
                  "pauses, between words and between CW elements — in about a second with the interference alone, "
                  "in 1–3 s when started in the middle of an over. The lamp shows <b>SEARCH</b> (with the "
                  "frequencies found so far), then <b>NULLING</b>."),
            ("b", ["The model follows receiver A's mode: the voice model in LSB / USB / AM / FM, the CW model in CW "
                   "(the estimator then looks at 200–3000 Hz on the receiver's sideband, the null is heard in your "
                   "filter all the same).",
                   "Not in the digital modes (DIGU / DIGL, FTX, RTTY, FreeDV): the networks would take a data signal "
                   "for interference. There Wideband runs instead, and the state text says so.",
                   "The interference must be coherent over at least about 400 Hz of the passband."]),
            ("h", "7. Manual setting"),
            ("b", ["Switch <b>AUTO</b> off. Find the minimum of the noise with <b>Phase</b>, then deepen it with "
                   "<b>Gain</b>; repeat Phase → Gain a couple of times.",
                   "Or, in the Div View window, <b>click or drag on the polar plot</b>: the distance from the centre "
                   "is the gain (the dashed ring is 0 dB), the angle is the phase. An orange ray from the centre "
                   "shows the setting; the plot's scale is held while you drag.",
                   "Handy: let AUTO find the null, then press <b>To Manual</b> in Div View — the values go to the "
                   "manual controls and AUTO goes off, so you can fine-tune by hand.",
                   "A manual null depends on the frequency: after a band change set it again (AUTO does it itself)."]),
            ("h", "8. The Div View window"),
            ("t", ([["Item", "What it is"],
                    ["Hold", "Freeze the multiplier in force; the estimate goes on."],
                    ["Combine", "Also use the second antenna against fading (experimental)."],
                    ["To Manual", "Copy the estimator's gain and phase to Gain / Phase and switch AUTO off."],
                    ["Restart", "Start the estimator's averaging over (for example after a band change)."],
                    ["Tau", "Time-constant of the averaging, default 0.2 s: longer is steadier, shorter follows faster."],
                    ["Thresh", "Coherence below which no multiplier is applied, default 0.25."],
                    ["Guard", "Wideband: the distance beyond each passband edge not used, default 1500 Hz."],
                    ["Width", "Wideband: from the passband's centre to each outer edge of the estimation band, "
                              "default 60000 Hz (at most 0.45 × the sample rate)."],
                    ["Polar plot", "The noise antenna's multiplier: green trail = the estimate, orange cross and ray "
                                   "= the manual setting, dashed ring = 0 dB. Click / drag to set it (AUTO off)."],
                    ["History", "60 s: green — the change of the passband's power (what you hear), blue — the depth of "
                                "the estimate, yellow — the coherence (0 … 1)."],
                    ["Readings", "24 values: source of RX1, rate, state, coherence, depth, delay, levels of both "
                                 "antennas and of the output in dBFS, sync events, …"]], [32, 138])),
            ("h", "9. Lamp states"),
            ("t", ([["Lamp", "Meaning"],
                    ["OFF", "Diversity off (or Hear is not Mix: \"Not heard\")."],
                    ["N/A", "Not available here; the reason is written next to it."],
                    ["WAIT", "PureSignal holds the pair (Protocol 2, transmitting) or the radio is starting."],
                    ["MANUAL", "AUTO off: the manual Gain / Phase are applied."],
                    ["START / ACQUIRE / SEARCH", "The estimator is starting / acquiring / searching (Passband Auto)."],
                    ["NULLING", "Cancelling; the text shows the depth in dB."],
                    ["NO NOISE", "No local noise found: the main antenna passes as it is."],
                    ["HELD", "Hold is on."],
                    ["ACQUIRE?", "Passband mode: press Acquire while only the interference is heard."],
                    ["HOLDING", "Passband modes: the interference is covered, the null is held."],
                    ["NO NNR", "Passband Auto: the network is not available at this sample rate — use Passband."]],
                   [35, 135])),
            ("h", "10. With FTX (FT8 / FT4 / WSPR / JS8)"),
            ("b", ["Works when FTX runs on receiver A (RX1): the decoders take the mixed signal.",
                   "Use <b>Wideband</b>: in an FT8 sub-band someone is almost always transmitting, so Passband / "
                   "Acquire has no pause to learn from. Passband Auto turns into Wideband there by itself.",
                   "Keep <b>AUTO</b> on: it follows band changes.",
                   "Protocol 2 with PureSignal: after each own transmission the estimator needs a moment again."]),
            ("h", "11. Checking with one antenna"),
            ("p", "Feed one antenna to both inputs through a splitter. With AUTO off and Gain 0 dB, the signal should "
                  "almost vanish at a phase near <b>180°</b>; the coherence reading should be close to 1. Over "
                  "Protocol 1, retune and see whether the phase stays where it was."),
            ("h", "12. Problems and the log"),
            ("b", ["<b>N/A</b>: the reason is shown (one ADC, receivers 3 / 4 or RX3 open, …).",
                   "<b>sync events</b> in the state line: the two ADCs' streams slip.",
                   "<b>Tools → Open Logs</b>, close the program and attach the newest log; diversity writes lines "
                   "starting with <font name='DVM'>ANAN diversity</font>. Logs: "
                   "<font name='DVM'>%LOCALAPPDATA%\\AetherSDR_ugly_fork\\logs</font>."]),
        ],
    },
    "ru": {
        "title": "Диверсити — подавление местных помех",
        "subtitle": "Ater-ugly_fork, сборка 1229 (AetherSDR для ANAN) · апплет Div и окно Div View",
        "footer": "Ater-ugly_fork · Руководство по диверсити · сборка 1205",
        "untested": "<b>Новое в сборках 1184–1205, на радио ещё не подтверждено.</b> Сообщайте, что "
                    "получается (с логом, см. последний раздел).",
        "fig": {"main_ant": "основная антенна", "noise_src": "источник помех", "noise_ant": "шумовая антенна",
                "radio": "ANAN (два АЦП)", "in1": "антенны RX1 (АЦП1)", "in2": "вход RX2 (АЦП2)"},
        "body": [
            ("h", "1. Что это делает"),
            ("p", "Приёмник A (RX1) собирается из смеси двух АЦП радио, оба настроены на частоту RX1. Второй АЦП "
                  "слушает <b>шумовую антенну</b>, которая громко слышит местную помеху и слабо — дальние станции. "
                  "Её сигнал поворачивается по фазе и масштабируется так, чтобы при сложении с сигналом основной "
                  "антенны помеха вычиталась, а полезная станция оставалась. Усиление и фазу задают вручную или их "
                  "находит и отслеживает адаптивный оценщик WDSP 2.2.0 (Warren Pratt, NR0V). Всё дальше — звук, "
                  "панорама, FTX — работает со смесью."),
            ("h", "2. Что нужно"),
            ("b", ["ANAN с <b>двумя АЦП</b>: ANAN-100D, 200D, 7000DLE, 8000DLE, Orion MkII (Protocol 2 или 1), "
                   "ANAN-G2 / G2-1K (Protocol 2).",
                   "<b>Protocol 2:</b> на приёмниках 1 и 2. На платах, где приёмники 3 / 4 занимают те же DDC, их "
                   "нужно закрыть (апплет подскажет). Пока PureSignal передаёт, диверсити ждёт (WAIT) и продолжает "
                   "после передачи.",
                   "<b>Protocol 1:</b> не вместе с приёмником 3 (он на том же DDC). PureSignal не мешает. Команды "
                   "синхронизации DDC там нет: после перестройки взаимная фаза может сдвинуться — AUTO подстроится, "
                   "ручную установку, возможно, придётся поправить.",
                   "Смешивается только приёмник A (RX1); остальные приёмники не меняются."]),
            ("h", "3. Шумовая антенна"),
            ("fig", "Основная антенна на входе RX1, шумовая — на входе RX2 (второй АЦП)."),
            ("b", ["Достаточно короткого провода, штыря 1–3 м или небольшой рамки. Ставьте её <b>ближе к источнику "
                   "помех</b> (дом, импульсный блок питания, линия электропередачи, соседский инвертор) и подальше от "
                   "основной антенны.",
                   "Подключите её коаксиалом ко <b>входу RX2</b> (второй АЦП) на задней панели.",
                   "<b>Осторожно на передаче:</b> если шумовая антенна близко к передающей, на вход RX2 при передаче "
                   "может попасть опасный уровень. Разнесите антенны или поставьте ограничитель."]),
            ("h", "4. Апплет Div"),
            ("p", "Открывается кнопкой <b>DIV</b> на панели апплетов."),
            ("t", ([["Элемент", "Что делает"],
                    ["DIV", "Включение и выключение диверсити."],
                    ["AUTO", "Оценщик сам находит усиление и фазу и держит их актуальными. Выключено — Gain / Phase вручную."],
                    ["Wideband / Passband / Passband Auto", "Wideband: шум по всему диапазону (импульсные блоки, ЛЭП), "
                                            "измеряется рядом с полосой — нажимать ничего не нужно. Passband: помеха "
                                            "только в полосе (трель инвертора) — нужен Acquire. Passband Auto: та же "
                                            "помеха, но находится сама — нейросеть не пускает полезную станцию в "
                                            "оценку (раздел 6)."],
                    ["Acquire", "Режим Passband: нажать в паузе, когда слышна одна помеха. Passband Auto: начать "
                                "поиск заново (нужно редко)."],
                    ["Лампа и состояние", "Что сейчас делает оценщик (таблица в разделе 9); в тексте — глубина в дБ."],
                    ["Gain / Phase", "Усиление (−40 … +20 дБ) и фаза (±180°) шумовой антенны. Вручную при выключенном "
                                     "AUTO; при включённом показывают значения оценщика."],
                    ["Hear: Main / Aux / Mix", "Слушать только основную антенну, только шумовую или смесь. Подавление "
                                               "слышно только в Mix."],
                    ["Ref: ADC1 / ADC2", "Опорная антенна — остаётся как есть; другая поворачивается и масштабируется. "
                                         "ADC1 — антенны RX1, ADC2 — вход RX2."],
                    ["Div View...", "Открывает окно Diversity (раздел 8)."]], [45, 125])),
            ("h", "5. Быстрый старт — широкополосный шум"),
            ("n", ["Нажмите <b>DIV</b>.",
                   "В строке <b>Hear</b> сравните <b>Main</b> и <b>Aux</b>: на Aux шум должен быть не тише, чем на "
                   "Main. Затем верните <b>Mix</b>.",
                   "Выберите <b>Wideband</b> и включите <b>AUTO</b>.",
                   "Лампа покажет <b>NULLING</b> и глубину в дБ. <b>NO NOISE</b> — местной помехи не видно, основная "
                   "антенна проходит без изменений."]),
            ("p", "В режиме Wideband подавление держится по всей панораме, а не только вокруг частоты приёма: "
                  "оценщик измеряет, как нужная поправка меняется по полосе (задержка между путями двух антенн и "
                  "различие их фильтров), а смеситель применяет её на каждой частоте. Помехи у краёв панорамы "
                  "давятся так же глубоко, как в центре."),
            ("h", "6. Помеха внутри полосы"),
            ("n", ["Выберите <b>Passband</b>, AUTO включён.",
                   "В паузе, когда слышна только помеха (без полезной станции), нажмите <b>Acquire</b>.",
                   "Лампа перейдёт в <b>NULLING</b>, затем в <b>HOLDING</b>: подавление держится.",
                   "Если горит <b>ACQUIRE?</b>, нажмите Acquire ещё раз в паузе."]),
            ("p", "<b>Passband Auto</b> обходится без Acquire. Оценщик демодулирует полосу основной антенны, как "
                  "приёмник, и пропускает её через нейросетевой шумодав (NNR): каждая частота идёт в оценку только "
                  "тогда, когда сеть считает её свободной от полезного сигнала. Поэтому он учится в паузах, между "
                  "словами и между посылками CW — примерно за секунду, если слышна одна помеха, и за 1–3 с, если "
                  "включён посреди передачи. Лампа показывает <b>SEARCH</b> (с числом найденных частот), затем "
                  "<b>NULLING</b>."),
            ("b", ["Модель следует за модой приёмника A: голосовая в LSB / USB / AM / FM, CW-модель в CW (тогда "
                   "оценщик смотрит полосу 200–3000 Гц на боковой приёмника, а подавление всё равно слышно в вашем "
                   "фильтре).",
                   "Не в цифровых модах (DIGU / DIGL, FTX, RTTY, FreeDV): сети приняли бы цифровой сигнал за помеху. "
                   "Там вместо него работает Wideband, и это написано в строке состояния.",
                   "Помеха должна быть когерентной хотя бы на 400 Гц полосы."]),
            ("h", "7. Ручная установка"),
            ("b", ["Выключите <b>AUTO</b>. Ползунком <b>Phase</b> найдите минимум шума, затем углубите его ползунком "
                   "<b>Gain</b>; повторите Phase → Gain пару раз.",
                   "Или в окне Div View <b>щёлкните или тяните точку по полярной диаграмме</b>: расстояние от центра "
                   "— усиление (пунктирное кольцо — 0 дБ), угол — фаза. Оранжевый луч из центра показывает "
                   "установку; пока тянете, масштаб диаграммы не меняется.",
                   "Удобно: дайте AUTO найти подавление, затем нажмите <b>To Manual</b> в Div View — значения "
                   "перейдут в ручные регуляторы, AUTO выключится, и можно подстроить руками.",
                   "Ручное подавление зависит от частоты: после смены диапазона его надо найти заново (AUTO делает "
                   "это сам)."]),
            ("h", "8. Окно Div View"),
            ("t", ([["Элемент", "Что это"],
                    ["Hold", "Заморозить текущий множитель; оценка продолжается."],
                    ["Combine", "Использовать вторую антенну и против замираний (экспериментально)."],
                    ["To Manual", "Перенести усиление и фазу оценщика в Gain / Phase и выключить AUTO."],
                    ["Restart", "Начать усреднение оценщика заново (например, после смены диапазона)."],
                    ["Tau", "Постоянная усреднения, по умолчанию 0,2 с: больше — устойчивее, меньше — быстрее."],
                    ["Thresh", "Когерентность, ниже которой множитель не применяется, по умолчанию 0,25."],
                    ["Guard", "Wideband: неиспользуемый отступ за каждым краем полосы, по умолчанию 1500 Гц."],
                    ["Width", "Wideband: от центра полосы до каждого внешнего края зоны оценки, по умолчанию "
                              "60000 Гц (не больше 0,45 × частоты дискретизации)."],
                    ["Полярная диаграмма", "Множитель шумовой антенны: зелёный след — оценка, оранжевые крестик и луч "
                                           "— ручная установка, пунктирное кольцо — 0 дБ. Щелчок / перетаскивание "
                                           "задают её (AUTO выключен)."],
                    ["История", "60 с: зелёная — изменение мощности в полосе (то, что слышно), синяя — глубина оценки, "
                                "жёлтая — когерентность (0 … 1)."],
                    ["Показания", "24 величины: источник RX1, частота дискретизации, состояние, когерентность, "
                                  "глубина, задержка, уровни обеих антенн и выхода в dBFS, sync events, …"]],
                   [38, 132])),
            ("h", "9. Состояния лампы"),
            ("t", ([["Лампа", "Значение"],
                    ["OFF", "Диверсити выключено (или Hear не Mix: «Not heard»)."],
                    ["N/A", "Здесь недоступно; причина написана рядом."],
                    ["WAIT", "Пару держит PureSignal (Protocol 2, передача) или радио запускается."],
                    ["MANUAL", "AUTO выключен: применяются ручные Gain / Phase."],
                    ["START / ACQUIRE / SEARCH", "Оценщик запускается / захватывает / ищет (Passband Auto)."],
                    ["NULLING", "Подавляет; в тексте — глубина в дБ."],
                    ["NO NOISE", "Местной помехи нет: основная антенна проходит без изменений."],
                    ["HELD", "Включён Hold."],
                    ["ACQUIRE?", "Режим Passband: нажмите Acquire, когда слышна одна помеха."],
                    ["HOLDING", "Режимы Passband: помеха накрыта, подавление держится."],
                    ["NO NNR", "Passband Auto: сеть недоступна на этой частоте дискретизации — выберите Passband."]],
                   [35, 135])),
            ("h", "10. Вместе с FTX (FT8 / FT4 / WSPR / JS8)"),
            ("b", ["Работает, если FTX на приёмнике A (RX1): декодеры получают смешанный сигнал.",
                   "Используйте <b>Wideband</b>: в полосе FT8 почти всегда кто-то передаёт, и Passband / Acquire "
                   "негде учиться. Passband Auto там сам переходит в Wideband.",
                   "Держите <b>AUTO</b> включённым: он следует за сменой диапазона.",
                   "Protocol 2 с PureSignal: после каждой своей передачи оценщику снова нужно мгновение."]),
            ("h", "11. Проверка одной антенной"),
            ("p", "Подайте одну антенну на оба входа через разветвитель. При выключенном AUTO и Gain 0 дБ сигнал должен "
                  "почти исчезнуть при фазе около <b>180°</b>; когерентность в показаниях — близка к 1. По Protocol 1 "
                  "перестройтесь и посмотрите, осталась ли фаза прежней."),
            ("h", "12. Если не работает, и лог"),
            ("b", ["<b>N/A</b>: причина показана (один АЦП, открыты приёмники 3 / 4 или RX3, …).",
                   "<b>sync events</b> в строке состояния: потоки двух АЦП расходятся.",
                   "<b>Tools → Open Logs</b>, закройте программу и приложите самый новый лог; диверсити пишет строки, "
                   "начинающиеся с <font name='DVM'>ANAN diversity</font>. Логи: "
                   "<font name='DVM'>%LOCALAPPDATA%\\AetherSDR_ugly_fork\\logs</font>."]),
        ],
    },
}

if __name__ == "__main__":
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out_dir, exist_ok=True)
    build("en", os.path.join(out_dir, "Diversity-Guide-EN.pdf"))
    build("ru", os.path.join(out_dir, "Diversity-Guide-RU.pdf"))
