#include "app/AutoStart.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <QSettings>
#endif

namespace sonar::autostart {

#ifndef Q_OS_WIN

namespace {
constexpr char kEntryName[] = "Sonero.desktop";

QString autostartDir() {
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
           QStringLiteral("/autostart");
}

// The program path inside the entry's Exec line, unquoted. Empty when the line is
// missing or not in the quoted form setEnabled() writes.
QString recordedExecPath(const QString& text) {
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        if (!line.startsWith(QLatin1String("Exec=\""))) continue;
        const qsizetype end = line.indexOf(QLatin1Char('"'), 6);
        if (end < 0) return {};
        QString path = line.mid(6, end - 6);
        path.replace(QLatin1String("\\\""), QLatin1String("\""));
        return path;
    }
    return {};
}
}  // namespace

QString desktopFilePath() {
    return autostartDir() + QLatin1Char('/') + QLatin1String(kEntryName);
}

QString executablePath() {
    // Inside an AppImage the running binary lives in a temporary mount that is gone
    // on the next boot; $APPIMAGE is the stable path of the bundle itself.
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty() && QFileInfo::exists(appImage)) return appImage;
    // A snap's binary lives under /snap/<name>/<revision>/, and the revision is
    // gone after the next refresh; /snap/bin/<name> is the launcher that stays.
    const QString snapName = qEnvironmentVariable("SNAP_NAME");
    if (!snapName.isEmpty()) return QStringLiteral("/snap/bin/") + snapName;
    return QCoreApplication::applicationFilePath();
}

bool isEnabled() { return QFileInfo::exists(desktopFilePath()); }

bool setEnabled(bool on) {
    const QString path = desktopFilePath();
    if (!on) return !QFileInfo::exists(path) || QFile::remove(path);

    if (!QDir().mkpath(autostartDir())) return false;
    // Quote the path so directories with spaces survive; Exec uses double quotes
    // per the Desktop Entry spec, with backslash-escaped inner quotes.
    QString exec = executablePath();
    exec.replace(QLatin1Char('"'), QLatin1String("\\\""));

    const QString contents =
        QStringLiteral(
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Sonero\n"
            "Comment=Audio mixer and router\n"
            "Exec=\"%1\" --background\n"
            "Icon=Sonero\n"
            "Terminal=false\n"
            "Categories=AudioVideo;Audio;Mixer;\n"
            "X-GNOME-Autostart-enabled=true\n")
            .arg(exec);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    file.write(contents.toUtf8());
    return file.commit();
}

QString execPathIn(const QString& desktopFile) {
    QFile file(desktopFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return recordedExecPath(QString::fromUtf8(file.readAll()));
}

bool refreshExecPath() {
    const QString recorded = execPathIn(desktopFilePath());
    if (recorded.isEmpty() || recorded == executablePath()) return false;
    // Only an authoritative run may take the entry over (see the header).
    const bool fromAppImage = !qEnvironmentVariable("APPIMAGE").isEmpty();
    return (fromAppImage || !QFileInfo::exists(recorded)) && setEnabled(true);
}

#else  // Q_OS_WIN

// Windows: a value under the user's Run key — what Task Manager's Startup apps lists
// and lets the user switch off. "Desktop file path" in the interface is then where
// that value lives, which is what Settings shows in its tooltip.

namespace {
constexpr char kValueName[] = "Sonero";

QString runKey() {
    // Test mode gets a key of its own, so a test run never edits the real login list.
    return QStandardPaths::isTestModeEnabled()
               ? QStringLiteral(R"(HKEY_CURRENT_USER\Software\SoneroTest\Run)")
               : QStringLiteral(
                     R"(HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run)");
}

// The program in a Run command: quoted (as setEnabled() writes it), or up to the
// first space.
QString programIn(const QString& command) {
    const QString trimmed = command.trimmed();
    if (trimmed.startsWith(QLatin1Char('"'))) {
        const qsizetype end = trimmed.indexOf(QLatin1Char('"'), 1);
        return end > 0 ? trimmed.mid(1, end - 1) : QString();
    }
    return trimmed.section(QLatin1Char(' '), 0, 0);
}
}  // namespace

QString desktopFilePath() { return runKey() + QLatin1Char('\\') + QLatin1String(kValueName); }

QString executablePath() {
    return QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
}

bool isEnabled() {
    const QSettings run(runKey(), QSettings::NativeFormat);
    return run.contains(QLatin1String(kValueName));
}

bool setEnabled(bool on) {
    QSettings run(runKey(), QSettings::NativeFormat);
    if (on) {
        run.setValue(QLatin1String(kValueName),
                     QStringLiteral("\"%1\" --background").arg(executablePath()));
    } else {
        run.remove(QLatin1String(kValueName));
    }
    run.sync();
    return run.status() == QSettings::NoError;
}

QString execPathIn(const QString& location) {
    const qsizetype split = location.lastIndexOf(QLatin1Char('\\'));
    if (split <= 0) return {};
    const QSettings key(location.left(split), QSettings::NativeFormat);
    return programIn(key.value(location.mid(split + 1)).toString());
}

bool refreshExecPath() {
    const QString recorded = execPathIn(desktopFilePath());
    if (recorded.isEmpty()) return false;
    if (QFileInfo(recorded) == QFileInfo(executablePath())) return false;
    // A copy that still exists keeps its entry; only a dead one is taken over.
    return !QFileInfo::exists(recorded) && setEnabled(true);
}

#endif  // Q_OS_WIN

}  // namespace sonar::autostart
