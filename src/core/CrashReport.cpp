#include "core/CrashReport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#if defined(Q_OS_LINUX)
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <QDateTime>
#include <QCoreApplication>
#include <windows.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#endif

namespace CrashReport {

void prune(const QString &folder, int keep)
{
    const auto reports = QDir(folder).entryInfoList({QStringLiteral("crash-*.txt")}, QDir::Files, QDir::Time);
    for (int i = keep; i < reports.size(); ++i) QFile::remove(reports.at(i).absoluteFilePath());
}

#if defined(Q_OS_LINUX)
namespace {
char reportPath[4096];
char header[256];
char altStack[64 * 1024];

void writeAll(int fd, const char *text)
{
    const size_t size = strlen(text);
    size_t done = 0;
    while (done < size) {
        const ssize_t n = write(fd, text + done, size - done);
        if (n <= 0) return;
        done += static_cast<size_t>(n);
    }
}

// Only async-signal-safe calls: mkdir, open, write, backtrace_symbols_fd.
void onFatalSignal(int signalNumber)
{
    for (char *p = reportPath + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(reportPath, 0700);
        *p = '/';
    }
    const int fd = open(reportPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        writeAll(fd, header);
        writeAll(fd, "signal: ");
        char digits[16];
        int n = 0;
        for (int v = signalNumber; v > 0 && n < 15; v /= 10) digits[n++] = static_cast<char>('0' + v % 10);
        for (int i = n - 1; i >= 0; --i) {
            const char one[2] = {digits[i], 0};
            writeAll(fd, one);
        }
        writeAll(fd, "\nbacktrace:\n");
        void *frames[64];
        const int count = backtrace(frames, 64);
        backtrace_symbols_fd(frames, count, fd);
        close(fd);
    }
    signal(signalNumber, SIG_DFL);
    raise(signalNumber);
}
} // namespace

void install(const QString &folder, const QString &version)
{
    prune(folder, KeptReports - 1);
    const QString name = QStringLiteral("/crash-%1-%2.txt").arg(static_cast<qint64>(time(nullptr))).arg(getpid());
    strncpy(reportPath, QFile::encodeName(folder + name).constData(), sizeof(reportPath) - 1);
    const QByteArray head = "Arcade Wheel " + version.toUtf8() + " crash report (stays on this computer)\n";
    strncpy(header, head.constData(), sizeof(header) - 1);
    // Warm up backtrace() so its first call does not allocate in the handler.
    void *warm[1];
    backtrace(warm, 1);
    stack_t stack{};
    stack.ss_sp = altStack;
    stack.ss_size = sizeof(altStack);
    sigaltstack(&stack, nullptr);
    struct sigaction action {};
    action.sa_handler = onFatalSignal;
    action.sa_flags = SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    for (const int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) sigaction(s, &action, nullptr);
}
#elif defined(Q_OS_WIN)
namespace {
wchar_t reportPath[4096];
char header[256];

void writeText(HANDLE file, const char *text)
{
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(strlen(text)), &written, nullptr);
}

// "module.dll+0x1234": enough to find the code without symbols on this computer.
void writeFrame(HANDLE file, const void *address)
{
    char line[640];
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(address), &module) &&
        module) {
        wchar_t path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
        const wchar_t *name = path;
        for (DWORD i = 0; i < length; ++i)
            if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
        snprintf(line, sizeof line, "  %ls+0x%llx\n", name,
                 static_cast<unsigned long long>(static_cast<const char *>(address) - reinterpret_cast<const char *>(module)));
    } else {
        snprintf(line, sizeof line, "  %p\n", address);
    }
    writeText(file, line);
}

void writeReport(const char *what, const void *address)
{
    for (wchar_t *p = reportPath + 3; *p; ++p) {
        if (*p != L'\\') continue;
        *p = L'\0';
        CreateDirectoryW(reportPath, nullptr);
        *p = L'\\';
    }
    const HANDLE file = CreateFileW(reportPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    writeText(file, header);
    writeText(file, what);
    if (address) {
        writeText(file, "at:\n");
        writeFrame(file, address);
    }
    writeText(file, "backtrace:\n");
    void *frames[62];
    const USHORT count = CaptureStackBackTrace(0, 62, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) writeFrame(file, frames[i]);
    CloseHandle(file);
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS *info)
{
    const EXCEPTION_RECORD *record = info ? info->ExceptionRecord : nullptr;
    char what[64];
    snprintf(what, sizeof what, "exception: 0x%08lx\n", record ? record->ExceptionCode : 0ul);
    writeReport(what, record ? record->ExceptionAddress : nullptr);
    return EXCEPTION_CONTINUE_SEARCH;
}

void onAbort(int)
{
    writeReport("signal: abort\n", nullptr);
    signal(SIGABRT, SIG_DFL);
    raise(SIGABRT);
}
} // namespace

void install(const QString &folder, const QString &version)
{
    prune(folder, KeptReports - 1);
    const QString path = QDir::toNativeSeparators(QStringLiteral("%1/crash-%2-%3.txt")
                                                      .arg(folder)
                                                      .arg(QDateTime::currentSecsSinceEpoch())
                                                      .arg(QCoreApplication::applicationPid()));
    const int length = path.left(static_cast<int>(std::size(reportPath)) - 1).toWCharArray(reportPath);
    reportPath[length] = L'\0';
    const QByteArray head = "Arcade Wheel " + version.toUtf8() + " crash report (stays on this computer)\n";
    strncpy_s(header, sizeof(header), head.constData(), _TRUNCATE);
    SetUnhandledExceptionFilter(onUnhandledException);
    signal(SIGABRT, onAbort);
}
#else
void install(const QString &, const QString &) {}
#endif

} // namespace CrashReport
