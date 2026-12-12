#include "Logging.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>

#include <csignal>
#include <cstdio>
#include <cstring>

#ifdef Q_OS_UNIX
#include <unistd.h>
#include <execinfo.h>
#endif

namespace
{
/// Rotate at 1 MB and keep a single previous file: enough for a support log,
/// small enough to stay out of the way.
constexpr qint64 kMaxLogSize = 1024 * 1024;

QMutex g_mutex;
QFile g_file;
QString g_path;
int g_crashFd = -1;

const char *levelTag(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:
        return "D";
    case QtInfoMsg:
        return "I";
    case QtWarningMsg:
        return "W";
    case QtCriticalMsg:
        return "C";
    case QtFatalMsg:
        return "F";
    }
    return "?";
}

void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    const QString file = context.file
                             ? QFileInfo(QString::fromUtf8(context.file)).fileName()
                             : QString();
    const QString where = file.isEmpty()
                              ? QString()
                              : QStringLiteral(" %1:%2").arg(file).arg(context.line);
    const QString line =
        QStringLiteral("%1 %2%3 %4")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                 QLatin1String(levelTag(type)), where, message);

    {
        QMutexLocker locker(&g_mutex);
        if (g_file.isOpen()) {
            g_file.write(line.toUtf8());
            g_file.write("\n", 1);
            g_file.flush();
        }
    }

    // Mirror to stderr: a launch from a terminal (scripts/run.sh) keeps showing
    // the same lines as before the file logging existed.
    std::fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
    std::fflush(stderr);

    if (type == QtFatalMsg)
        std::abort();
}

/// Fatal signals are written with async-signal-safe calls only, so the crash is
/// still recorded when the message handler or Qt itself cannot run anymore.
void crashHandler(int sig)
{
    const char *name = "fatal signal";
    switch (sig) {
    case SIGSEGV:
        name = "SIGSEGV";
        break;
    case SIGABRT:
        name = "SIGABRT";
        break;
#ifdef SIGBUS
    case SIGBUS:
        name = "SIGBUS";
        break;
#endif
#ifdef SIGFPE
    case SIGFPE:
        name = "SIGFPE";
        break;
#endif
#ifdef SIGILL
    case SIGILL:
        name = "SIGILL";
        break;
#endif
    }

#ifdef Q_OS_UNIX
    if (g_crashFd >= 0) {
        ::write(g_crashFd, "\n*** ", 5);
        ::write(g_crashFd, name, std::strlen(name));
        ::write(g_crashFd, " ***\n", 5);
        void *frames[64];
        const int count = backtrace(frames, 64);
        backtrace_symbols_fd(frames, count, g_crashFd);
    }
#endif

    // Put the default handler back so the system can still save a core dump.
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void installCrashHandler()
{
#ifdef Q_OS_UNIX
    std::signal(SIGSEGV, crashHandler);
    std::signal(SIGABRT, crashHandler);
    std::signal(SIGBUS, crashHandler);
    std::signal(SIGFPE, crashHandler);
    std::signal(SIGILL, crashHandler);
#endif
}
} // namespace

void Logging::install()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                        + QStringLiteral("/StickyNotes");
    QDir().mkpath(dir);
    g_path = dir + QStringLiteral("/sticky-notes.log");

    if (QFileInfo(g_path).size() > kMaxLogSize) {
        QFile::remove(g_path + QStringLiteral(".1"));
        QFile::rename(g_path, g_path + QStringLiteral(".1"));
    }

    g_file.setFileName(g_path);
    if (g_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        g_crashFd = g_file.handle();

    qInstallMessageHandler(messageHandler);
    installCrashHandler();
}

QString Logging::filePath()
{
    return g_path;
}
