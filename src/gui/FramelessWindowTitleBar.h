#pragma once

#include <QWidget>

class QLabel;

namespace AetherSDR {

class FramelessWindowTitleBar : public QWidget {
    Q_OBJECT

public:
    // Build 404: scale -- the bar's height, its text and its buttons, as a
    // multiple of the original 18 px bar (the settings windows use 1.5).
    explicit FramelessWindowTitleBar(const QString& title, QWidget* parent = nullptr, double scale = 1.0);

    void setTitleText(const QString& title);
    // ANAN fork build 1058: only the x -- no minimize / maximize buttons and
    // no double-click maximize (for a window with no taskbar button of its
    // own, which could not be brought back once minimized).
    void setCloseOnly(bool on);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QLabel* m_titleLabel{nullptr};
    QWidget* m_minButton{nullptr};   // build 1058
    QWidget* m_maxButton{nullptr};   // build 1058
    bool     m_closeOnly{false};     // build 1058
};

} // namespace AetherSDR
