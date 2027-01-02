#include "backend/autostart_file.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QSaveFile>

ncc::app::AutostartFile::AutostartFile(const QString& path, const QString& name, const QString& exec)
    : path(path),
      entry(QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nNoDisplay=true\nExec=%2\n")
                .arg(name, exec)
                .toUtf8()) {}

bool ncc::app::AutostartFile::available() const {
    return !path.isEmpty();
}

QString ncc::app::AutostartFile::set_enabled(bool enabled) const {
    if (!available()) {
        return QString();
    }
    QFile current(path);
    if (!enabled) {
        return !current.exists() || current.remove() ? QString() : current.errorString();
    }

    if (current.open(QIODevice::ReadOnly) && current.readAll() == entry) {
        return QString();
    }
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile file(path);  // Replaces the file in one step, so it is never half written.
    if (!file.open(QIODevice::WriteOnly) || file.write(entry) != entry.size() || !file.commit()) {
        return file.errorString();
    }
    return QString();
}
