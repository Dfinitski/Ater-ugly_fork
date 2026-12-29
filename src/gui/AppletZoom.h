#pragma once

// ANAN fork build 1215 (operator, 29.12: "a user showed me how the same applet
// in another program scales freely and smoothly by the user -- let us try to
// make the MIC applet scalable, I want to see what comes out").
//
// AppletZoom scales a widget tree as a whole: every descendant's explicit
// minimum and maximum sizes, the numbers in "Npx" of every style sheet (font
// sizes, paddings, radii, handle sizes), explicit fonts (the root's font too,
// which the children without a font of their own inherit), button icon sizes,
// and every layout's margins and spacing. The values at scale 1 are recorded
// the first time a widget or layout is seen; scale 1 puts them back exactly.
//
// The tree's own code keeps working on it: a style sheet set afterwards (a
// button's state, a theme switch) is taken as the new scale-1 sheet and scaled
// again on the next event-loop turn; a size set afterwards (not the one this
// class last applied) becomes the new scale-1 size at the next apply.
// Pop-up windows inside the tree (combo lists) are left alone. Custom-painted
// widgets with fixed metrics of their own scale through the extra hook.
//
// Header-only: no build-file change.

#include <QAbstractButton>
#include <QEvent>
#include <QFont>
#include <QGridLayout>
#include <QHash>
#include <QLayout>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>

namespace AetherSDR {

class AppletZoom : public QObject {
public:
    explicit AppletZoom(QWidget* root) : QObject(root), m_root(root) {}

    qreal scale() const { return m_scale; }

    // Called after every apply with the scale in force (custom-painted widgets).
    void setExtraApply(std::function<void(qreal)> fn) { m_extra = std::move(fn); }

    // Rounded to 2 % steps, so a slow drag does not restyle at every pixel.
    void setScale(qreal s)
    {
        if (!m_root)
            return;
        s = std::round(s * 50.0) / 50.0;
        if (s <= 0.0)
            s = 1.0;
        if (m_applied && std::abs(s - m_scale) < 1e-6)
            return;
        m_scale = s;
        apply();
    }

    // Re-records new widgets and applies the current scale to everything.
    void apply()
    {
        if (!m_root)
            return;
        m_applying = true;
        recordTree();
        for (auto it = m_widgets.begin(); it != m_widgets.end(); ++it)
            applyWidget(static_cast<QWidget*>(it.key()), it.value());
        for (auto it = m_layouts.begin(); it != m_layouts.end(); ++it)
            applyLayout(static_cast<QLayout*>(it.key()), it.value());
        m_applying = false;
        m_applied = true;
        if (m_extra)
            m_extra(m_scale);
        m_root->updateGeometry();
    }

    // "10px" -> "15px" at 1.5; zero stays zero, anything else at least 1 px.
    static QString scaleSheet(const QString& src, qreal s)
    {
        if (src.isEmpty() || std::abs(s - 1.0) < 1e-6)
            return src;
        static const QRegularExpression re(QStringLiteral("(\\d+(?:\\.\\d+)?)px"));
        QString out;
        out.reserve(src.size() + 16);
        qsizetype last = 0;
        auto itr = re.globalMatch(src);
        while (itr.hasNext()) {
            const QRegularExpressionMatch m = itr.next();
            out += src.mid(last, m.capturedStart() - last);
            const double v = m.captured(1).toDouble();
            const long n = v == 0.0 ? 0L : std::max(1L, std::lround(v * s));
            out += QString::number(n) + QStringLiteral("px");
            last = m.capturedEnd();
        }
        out += src.mid(last);
        return out;
    }

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override
    {
        if (ev->type() == QEvent::StyleChange && !m_applying) {
            auto it = m_widgets.find(obj);
            if (it != m_widgets.end()) {
                auto* w = static_cast<QWidget*>(obj);
                if (w->styleSheet() != it.value().appliedSheet) {
                    // The widget's own code set a new sheet: that is scale 1 now.
                    it.value().sheet = w->styleSheet();
                    it.value().appliedSheet = it.value().sheet;
                    if (std::abs(m_scale - 1.0) > 1e-6)
                        scheduleSheets();
                }
            }
        }
        return QObject::eventFilter(obj, ev);
    }

private:
    struct WidgetBase {
        QSize minS, maxS;           // scale 1
        QSize appliedMin, appliedMax;
        bool sizes{true};           // false: a layout of its own sets them
        bool hasFont{false};
        QFont font;
        qreal pointSize{-1.0};
        int pixelSize{-1};
        QString sheet, appliedSheet;
        QSize iconSize;             // invalid: not a button with an icon
    };
    struct LayoutBase {
        QMargins margins;
        int spacing{-1}, hSpacing{-1}, vSpacing{-1};
    };

    bool inTree(QWidget* w) const
    {
        // A pop-up (a combo's list) is a window of its own: not scaled.
        return w && (w == m_root || w->window() == m_root->window());
    }

    void recordWidget(QWidget* w)
    {
        if (!inTree(w) || m_widgets.contains(w))
            return;
        WidgetBase b;
        b.minS = w->minimumSize();
        b.maxS = w->maximumSize();
        b.appliedMin = b.minS;
        b.appliedMax = b.maxS;
        // A layout with a size constraint writes the widget's sizes itself on
        // every activation: scaling them would compound.
        if (QLayout* own = w->layout()) {
            const QLayout::SizeConstraint c = own->sizeConstraint();
            b.sizes = c == QLayout::SetDefaultConstraint || c == QLayout::SetNoConstraint;
        }
        b.hasFont = w == m_root || w->testAttribute(Qt::WA_SetFont);
        b.font = w->font();
        b.pointSize = b.font.pointSizeF();
        b.pixelSize = b.font.pixelSize();
        if (w == m_root && !w->testAttribute(Qt::WA_SetFont))
            b.pointSize = -2.0;     // marks "inherited": scale 1 restores inheritance
        b.sheet = w->styleSheet();
        b.appliedSheet = b.sheet;
        if (auto* btn = qobject_cast<QAbstractButton*>(w); btn && !btn->icon().isNull())
            b.iconSize = btn->iconSize();
        m_widgets.insert(w, b);
        w->installEventFilter(this);
        connect(w, &QObject::destroyed, this, [this](QObject* o) { m_widgets.remove(o); });
    }

    void recordLayout(QLayout* l)
    {
        if (!l || m_layouts.contains(l) || !inTree(l->parentWidget()))
            return;
        LayoutBase b;
        b.margins = l->contentsMargins();
        if (auto* g = qobject_cast<QGridLayout*>(l)) {
            b.hSpacing = g->horizontalSpacing();
            b.vSpacing = g->verticalSpacing();
        } else {
            b.spacing = l->spacing();
        }
        m_layouts.insert(l, b);
        connect(l, &QObject::destroyed, this, [this](QObject* o) { m_layouts.remove(o); });
    }

    void recordTree()
    {
        recordWidget(m_root);
        const auto widgets = m_root->findChildren<QWidget*>();
        for (QWidget* w : widgets)
            recordWidget(w);
        const auto layouts = m_root->findChildren<QLayout*>();
        for (QLayout* l : layouts)
            recordLayout(l);
    }

    int px(int v) const
    {
        if (v <= 0)
            return v;
        return std::max(1, static_cast<int>(std::lround(v * m_scale)));
    }

    QSize scaledMin(const QSize& b) const { return QSize(px(b.width()), px(b.height())); }
    QSize scaledMax(const QSize& b) const
    {
        return QSize(b.width() >= QWIDGETSIZE_MAX ? QWIDGETSIZE_MAX : px(b.width()),
                     b.height() >= QWIDGETSIZE_MAX ? QWIDGETSIZE_MAX : px(b.height()));
    }

    void applyWidget(QWidget* w, WidgetBase& b)
    {
        if (w != m_root && b.sizes) {
            // Sizes the widget's own code changed since: the new scale 1.
            if (w->minimumSize() != b.appliedMin)
                b.minS = w->minimumSize();
            if (w->maximumSize() != b.appliedMax)
                b.maxS = w->maximumSize();
            const QSize mn = scaledMin(b.minS);
            const QSize mx = scaledMax(b.maxS);
            // Growing: the maximum first, so the new minimum is never above
            // it; shrinking: the minimum first, so the new maximum is never
            // below it.
            const bool growing = mn.width() > w->maximumWidth() || mn.height() > w->maximumHeight();
            if (growing) {
                if (w->maximumSize() != mx)
                    w->setMaximumSize(mx);
                if (w->minimumSize() != mn)
                    w->setMinimumSize(mn);
            } else {
                if (w->minimumSize() != mn)
                    w->setMinimumSize(mn);
                if (w->maximumSize() != mx)
                    w->setMaximumSize(mx);
            }
            b.appliedMin = w->minimumSize();
            b.appliedMax = w->maximumSize();
        }
        if (b.hasFont) {
            if (b.pointSize == -2.0 && std::abs(m_scale - 1.0) < 1e-6) {
                w->setFont(QFont());   // back to the inherited font
            } else {
                QFont f = b.font;
                if (b.pointSize == -2.0) {
                    const qreal pt = b.font.pointSizeF();
                    if (pt > 0.0)
                        f.setPointSizeF(pt * m_scale);
                    else if (b.font.pixelSize() > 0)
                        f.setPixelSize(px(b.font.pixelSize()));
                } else if (b.pointSize > 0.0) {
                    f.setPointSizeF(b.pointSize * m_scale);
                } else if (b.pixelSize > 0) {
                    f.setPixelSize(px(b.pixelSize));
                }
                if (w->font() != f)
                    w->setFont(f);
            }
        }
        if (b.iconSize.isValid()) {
            if (auto* btn = qobject_cast<QAbstractButton*>(w)) {
                const QSize is(px(b.iconSize.width()), px(b.iconSize.height()));
                if (btn->iconSize() != is)
                    btn->setIconSize(is);
            }
        }
        applySheet(w, b);
    }

    void applySheet(QWidget* w, WidgetBase& b)
    {
        if (w->styleSheet() != b.appliedSheet)
            b.sheet = w->styleSheet();   // set by the widget's code meanwhile
        const QString want = scaleSheet(b.sheet, m_scale);
        b.appliedSheet = want;
        if (w->styleSheet() != want) {
            const bool was = m_applying;
            m_applying = true;
            w->setStyleSheet(want);
            m_applying = was;
        }
    }

    void applyLayout(QLayout* l, const LayoutBase& b)
    {
        const QMargins m(px(b.margins.left()), px(b.margins.top()),
                         px(b.margins.right()), px(b.margins.bottom()));
        if (l->contentsMargins() != m)
            l->setContentsMargins(m);
        if (auto* g = qobject_cast<QGridLayout*>(l)) {
            if (b.hSpacing >= 0 && g->horizontalSpacing() != px(b.hSpacing))
                g->setHorizontalSpacing(px(b.hSpacing));
            if (b.vSpacing >= 0 && g->verticalSpacing() != px(b.vSpacing))
                g->setVerticalSpacing(px(b.vSpacing));
        } else if (b.spacing >= 0 && l->spacing() != px(b.spacing)) {
            l->setSpacing(px(b.spacing));
        }
    }

    void scheduleSheets()
    {
        if (m_sheetsPending)
            return;
        m_sheetsPending = true;
        QTimer::singleShot(0, this, [this]() {
            m_sheetsPending = false;
            m_applying = true;
            for (auto it = m_widgets.begin(); it != m_widgets.end(); ++it)
                applySheet(static_cast<QWidget*>(it.key()), it.value());
            m_applying = false;
        });
    }

    QWidget* m_root{nullptr};
    qreal m_scale{1.0};
    bool m_applied{false};
    bool m_applying{false};
    bool m_sheetsPending{false};
    std::function<void(qreal)> m_extra;
    QHash<QObject*, WidgetBase> m_widgets;
    QHash<QObject*, LayoutBase> m_layouts;
};

} // namespace AetherSDR
