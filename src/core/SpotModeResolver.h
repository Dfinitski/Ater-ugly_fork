#pragma once

#include <QString>
#include <QStringList>

namespace AetherSDR::SpotModeResolver {

QString extractSpotModeFromComment(const QString& comment);

QString inferSpotModeFromBand(double rxFreqMhz);

QString mapSpotModeToRadioMode(const QString& spotMode, double rxFreqMhz);

// All-in-one: explicit mode → comment parse → band-plan inference → radio mode.
// Returns empty string if no radio mode could be determined.
QString resolveSpotRadioMode(const QString& explicitMode,
                             const QString& comment,
                             double rxFreqMhz);

// ANAN fork build 1139 (a user, 25.12: "a callsign picked in the Cluster or on
// the panadapter switches to DIGL even from RTTY, though the spot is RTTY;
// the decoding window goes"): the same for a slice that offers these modes
// and is in currentMode now --
//   - an RTTY spot goes to RTTY when the slice offers it (DIGL otherwise, as
//     before: a radio with no RTTY mode);
//   - a mode only guessed from the band plan (none in the spot or its
//     comment) does not move a slice that is in a data mode already (RTTY,
//     DIGU, DIGL) to another data mode;
//   - empty: no change.
QString resolveSpotRadioModeFor(const QString& explicitMode,
                                const QString& comment,
                                double rxFreqMhz,
                                const QStringList& offeredModes,
                                const QString& currentMode);

} // namespace AetherSDR::SpotModeResolver
