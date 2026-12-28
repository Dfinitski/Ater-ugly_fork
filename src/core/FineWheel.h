#pragma once

// ANAN fork build 1181 (operator, 27.12: "the mouse wheel's tuning step ten
// times smaller while CTRL or SHIFT is held, chosen in the hotkeys"): the
// modifier of the fine wheel step, AppSettings "FineWheelModifier" = "Ctrl"
// (default), "Shift" or "Off" -- set in the Keyboard Shortcuts window. Read
// by the panadapter and the VFO flag at each wheel notch.

#include "core/AppSettings.h"

#include <Qt>
#include <QString>

namespace AetherSDR {

inline QString fineWheelModifierSetting()
{
    return AppSettings::instance()
        .value(QStringLiteral("FineWheelModifier"), QStringLiteral("Ctrl")).toString();
}

inline bool fineWheelHeld(Qt::KeyboardModifiers mods)
{
    const QString m = fineWheelModifierSetting();
    if (m == QLatin1String("Ctrl"))
        return (mods & Qt::ControlModifier) != 0;
    if (m == QLatin1String("Shift"))
        return (mods & Qt::ShiftModifier) != 0;
    return false;
}

// The step of a fine notch: a tenth of the step, 1 Hz at least.
inline int fineWheelStepHz(int stepHz)
{
    return stepHz >= 10 ? stepHz / 10 : 1;
}

} // namespace AetherSDR
