#pragma once

// ANAN fork build 1116: where the neural decoders' models that ship with the
// program are (builds 1106 / 1107: DeepRTTY, DeepCW, DeepFist), on every
// system:
//   <exe dir>/models/<name>                 Windows (portable folder), build trees
//   <exe dir>/../Resources/models/<name>    macOS (AetherSDR.app/Contents/Resources)
//   <exe dir>/../share/aethersdr/models/<name>   Linux install / AppImage (usr/bin)
// The build (CMakeLists POST_BUILD) and the install rules put them there.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>

namespace AetherSDR::BundledModels {

// The folder of the shipped model `name` ("deeprtty", "deepcw", "deepfist")
// that holds `file`; empty when the program has none.
inline QString find(const QString& name, const QString& file)
{
    const QString exe = QCoreApplication::applicationDirPath();
    if (exe.isEmpty())
        return {};
    const QStringList roots = {exe + QStringLiteral("/models"),
                               exe + QStringLiteral("/../Resources/models"),
                               exe + QStringLiteral("/../share/aethersdr/models")};
    for (const QString& root : roots) {
        const QString dir = QDir::cleanPath(root + QLatin1Char('/') + name);
        if (QFileInfo::exists(dir + QLatin1Char('/') + file))
            return dir;
    }
    return {};
}

// For CwModelAssets, which checks the files in place and writes a lock file
// beside them: the shipped folder itself where the program may write there
// (the portable Windows folder, a build tree), otherwise `cacheDir` (the
// download cache in the app data) with the shipped files copied in once --
// an AppImage and a signed macOS bundle are read-only. Empty when the program
// has no shipped copy (the download path as before).
inline QString usableDir(const QString& name, const QStringList& files, const QString& cacheDir)
{
    if (files.isEmpty())
        return {};
    const QString src = find(name, files.first());
    if (src.isEmpty())
        return {};
#ifndef Q_OS_MACOS
    const QString beside = QDir::cleanPath(QCoreApplication::applicationDirPath()
                                           + QStringLiteral("/models/") + name);
    if (src == beside && QFileInfo(src).isWritable())
        return src;
#endif
    if (cacheDir.isEmpty() || !QDir().mkpath(cacheDir))
        return {};
    for (const QString& f : files) {
        const QString from = src + QLatin1Char('/') + f;
        const QString to = cacheDir + QLatin1Char('/') + f;
        // A file already there is left to CwModelAssets' size / SHA-256 check.
        if (QFileInfo::exists(from) && !QFileInfo::exists(to))
            QFile::copy(from, to);
    }
    return cacheDir;
}

} // namespace AetherSDR::BundledModels
