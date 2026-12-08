#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <filesystem>

namespace pp {

inline QString fileName(const std::filesystem::path& path) {
#ifdef _WIN32
    return QString::fromStdWString(path.native());
#else
    return QFile::decodeName(path.c_str());
#endif
}

inline QString executableName(QString name) {
#ifdef _WIN32
    name += ".exe";
#endif
    return name;
}

inline QString workerPath(const QString& name) {
    return QDir(QCoreApplication::applicationDirPath()).filePath(executableName(name));
}

#ifndef _WIN32
inline QString mediaTool(const QString& name) {
    if (QCoreApplication::instance()) {
        const QFileInfo adjacent(workerPath(name));
        if (adjacent.isFile() && adjacent.isExecutable())
            return adjacent.absoluteFilePath();
    }
    QStringList paths;
    for (const auto& path : QFile::decodeName(qgetenv("PATH")).split(QDir::listSeparator()))
        if (QDir::isAbsolutePath(path))
            paths.append(path);
#ifdef __APPLE__
    // Finder launches do not inherit the Homebrew PATH set by the user's shell.
    paths.append({"/opt/homebrew/bin", "/usr/local/bin"});
#endif
    return QStandardPaths::findExecutable(name, paths);
}
#endif

} // namespace pp
