// AetherSDR ANAN fork ("AetherSDR_ugly_fork"), build 449: the fork's own name
// for its data, so that it and the original AetherSDR can be installed and
// run on one computer without sharing (and spoiling) each other's settings
// database, logs, themes, presets and caches.
//
// Every per-user directory the program used as <GenericConfigLocation>/AetherSDR
// is <GenericConfigLocation>/AetherSDR_ugly_fork in the fork, and the Qt
// application / organization name is "AetherSDR_ugly_fork" (so the
// AppData / AppConfig / cache locations differ as well). The first start of a
// fork build that has no directory of its own copies the user's settings from
// the AetherSDR directory (SettingsPaths::copyFromUpstreamOnce()).
#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QtGlobal>

namespace AetherSDR {

inline constexpr const char* kForkAppName = "AetherSDR_ugly_fork";

// "/AetherSDR_ugly_fork": appended to a QStandardPaths location.
inline QString forkDataDir()
{
    return QStringLiteral("/AetherSDR_ugly_fork");
}

// The original program's directory name under the same locations.
inline QString upstreamDataDir()
{
    return QStringLiteral("/AetherSDR");
}

// ANAN fork build 1064 (operator, 14.12: two copies of the program, each with
// its own transceiver). A copy started with "--profile NAME" keeps its
// settings in <GenericConfigLocation>/AetherSDR_ugly_fork_NAME (main.cpp sets
// AETHER_SETTINGS_DIR to it before anything opens a store). The files that
// lived outside the settings directory and would be shared between the two
// copies -- the PureSignal corrections, the memory channels, the MIDI
// settings -- follow the profile too. These read the variable directly, so a
// file using them needs no settings sources linked.
//
// The explicit profile's directory; empty for the ordinary one.
inline QString settingsProfileDir()
{
    const QString dir = qEnvironmentVariable("AETHER_SETTINGS_DIR").trimmed();
    return dir.isEmpty() ? QString() : QDir::cleanPath(dir);
}

// The profile's name for the window title: NAME for a --profile directory,
// the folder name for any other explicit one; empty for the ordinary one.
inline QString settingsProfileName()
{
    const QString dir = settingsProfileDir();
    if (dir.isEmpty())
        return QString();
    const QString name = QFileInfo(dir).fileName();
    const QString prefix = QString::fromLatin1(kForkAppName) + QLatin1Char('_');
    return name.startsWith(prefix) && name.size() > prefix.size() ? name.mid(prefix.size()) : name;
}

} // namespace AetherSDR
