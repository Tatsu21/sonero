#include <QtTest>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <QSettings>
#endif

#include "app/AutoStart.h"

namespace autostart = sonar::autostart;

class AutoStartTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void init();
    void disabledWhenNoFile();
    void enableCreatesValidEntry();
    void disableRemovesEntry();
    void enableIsIdempotent();
    void refreshDoesNothingWhenDisabled();
    void refreshLeavesACurrentEntryAlone();
    void refreshRewritesWhenTheRecordedProgramIsGone();
    void refreshWillNotHijackAnEntryThatStillWorks();

private:
    // Writes an entry whose Exec points at `program`, as an older run would have.
    static void writeEntryPointingAt(const QString& program);
    // The entry as stored: the desktop file's text, or the Run value on Windows.
    static QString entryText();
    // A program path that does not exist, and one that does but is not this one.
    static QString missingProgram();
    static QString otherProgram();
};

#ifdef Q_OS_WIN
// The Run value lives at desktopFilePath(): "<key>\<value name>".
QString AutoStartTest::entryText() {
    const QString location = autostart::desktopFilePath();
    const qsizetype split = location.lastIndexOf(QLatin1Char('\\'));
    const QSettings key(location.left(split), QSettings::NativeFormat);
    return key.value(location.mid(split + 1)).toString();
}

void AutoStartTest::writeEntryPointingAt(const QString& program) {
    const QString location = autostart::desktopFilePath();
    const qsizetype split = location.lastIndexOf(QLatin1Char('\\'));
    QSettings key(location.left(split), QSettings::NativeFormat);
    key.setValue(location.mid(split + 1), QStringLiteral("\"%1\" --background").arg(program));
    key.sync();
}

QString AutoStartTest::missingProgram() { return QStringLiteral(R"(C:\nonexistent\Sonero.exe)"); }
QString AutoStartTest::otherProgram() {
    return QDir::toNativeSeparators(qEnvironmentVariable("SystemRoot") +
                                    QStringLiteral("/System32/cmd.exe"));
}
#else
QString AutoStartTest::entryText() {
    QFile f(autostart::desktopFilePath());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll());
}

QString AutoStartTest::missingProgram() {
    return QStringLiteral("/nonexistent/Sonero-0.0.1-x86_64.AppImage");
}
QString AutoStartTest::otherProgram() { return QStringLiteral("/bin/sh"); }

void AutoStartTest::writeEntryPointingAt(const QString& program) {
    QDir().mkpath(QFileInfo(autostart::desktopFilePath()).absolutePath());
    QFile f(autostart::desktopFilePath());
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral("[Desktop Entry]\n"
                           "Type=Application\n"
                           "Name=Sonero\n"
                           "Exec=\"%1\" --background\n")
                .arg(program)
                .toUtf8());
}
#endif

void AutoStartTest::initTestCase() {
    QStandardPaths::setTestModeEnabled(true);  // never touch the real autostart dir
    QCoreApplication::setOrganizationName(QStringLiteral("SoneroTest"));
    QCoreApplication::setApplicationName(QStringLiteral("SoneroTest"));
}

void AutoStartTest::cleanupTestCase() {
#ifdef Q_OS_WIN
    // The scratch key test mode wrote to; the real Run key was never opened.
    QSettings software(QStringLiteral(R"(HKEY_CURRENT_USER\Software)"), QSettings::NativeFormat);
    software.remove(QStringLiteral("SoneroTest"));
#endif
}

void AutoStartTest::init() {
#ifdef Q_OS_WIN
    autostart::setEnabled(false);
#else
    QFile::remove(autostart::desktopFilePath());
#endif
}

void AutoStartTest::disabledWhenNoFile() {
    QVERIFY(!autostart::isEnabled());
#ifdef Q_OS_WIN
    // Test mode must never point at the real login list.
    QVERIFY(autostart::desktopFilePath().contains(QStringLiteral("SoneroTest")));
    QVERIFY(!autostart::desktopFilePath().contains(QStringLiteral("CurrentVersion")));
#else
    QVERIFY(autostart::desktopFilePath().endsWith(QStringLiteral("/autostart/Sonero.desktop")));
#endif
}

void AutoStartTest::enableCreatesValidEntry() {
    QVERIFY(autostart::setEnabled(true));
    QVERIFY(autostart::isEnabled());

    const QString text = entryText();
#ifndef Q_OS_WIN
    QVERIFY(text.startsWith(QStringLiteral("[Desktop Entry]")));
    QVERIFY(text.contains(QStringLiteral("Type=Application")));
    QVERIFY(text.contains(QStringLiteral("Name=Sonero")));
#endif
    // Must launch hidden, otherwise every login pops a window.
    QVERIFY(text.contains(QStringLiteral("--background")));
    // The Exec line must point at a real, absolute program path.
    const QString exec = autostart::executablePath();
    QVERIFY(!exec.isEmpty());
    QVERIFY(QFileInfo(exec).isAbsolute());
    QVERIFY(text.contains(exec));
}

void AutoStartTest::disableRemovesEntry() {
    QVERIFY(autostart::setEnabled(true));
    QVERIFY(autostart::isEnabled());
    QVERIFY(autostart::setEnabled(false));
    QVERIFY(!autostart::isEnabled());
    // Disabling again on an already-absent file is not an error.
    QVERIFY(autostart::setEnabled(false));
}

void AutoStartTest::enableIsIdempotent() {
    QVERIFY(autostart::setEnabled(true));
    const QString first = autostart::desktopFilePath();
    QVERIFY(autostart::setEnabled(true));  // rewriting must not fail or duplicate
    QCOMPARE(autostart::desktopFilePath(), first);
    QVERIFY(autostart::isEnabled());
}

// Autostart off: nothing to keep in step, and nothing may be created.
void AutoStartTest::refreshDoesNothingWhenDisabled() {
    QVERIFY(!autostart::isEnabled());
    QVERIFY(!autostart::refreshExecPath());
    QVERIFY(!autostart::isEnabled());
}

void AutoStartTest::refreshLeavesACurrentEntryAlone() {
    QVERIFY(autostart::setEnabled(true));
    QVERIFY(!autostart::refreshExecPath());  // already points here
}

// The AppImage case: the bundle the entry was switched on with is gone, so the
// entry is dead and this run takes it over.
void AutoStartTest::refreshRewritesWhenTheRecordedProgramIsGone() {
    writeEntryPointingAt(missingProgram());
    QVERIFY(autostart::refreshExecPath());

    const QString text = entryText();
    QVERIFY(text.contains(autostart::executablePath()));
    QVERIFY(!text.contains(QStringLiteral("nonexistent")));
    QVERIFY(text.contains(QStringLiteral("--background")));
}

// A source-tree run must not steal the login entry from a working install.
void AutoStartTest::refreshWillNotHijackAnEntryThatStillWorks() {
    QVERIFY(qEnvironmentVariable("APPIMAGE").isEmpty());  // not an AppImage run
    writeEntryPointingAt(otherProgram());                 // a program that exists
    QVERIFY(!autostart::refreshExecPath());
    QVERIFY(entryText().contains(otherProgram()));
}

QTEST_GUILESS_MAIN(AutoStartTest)
#include "AutoStartTest.moc"
