#include <ArcadeHotkeys.h>
#include "WindowsBackend.h"
#include "core/WheelPaths.h"
#include "install/AppInstaller.h"

#ifdef Q_OS_WIN

#include <QByteArray>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QCursor>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QQuickWindow>
#include <QRect>
#include <QScreen>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QThread>
#include <QUuid>

#include <commctrl.h>
#include <commoncontrols.h>
#include <dwmapi.h>
#include <powrprof.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <cwchar>
#include <future>
#include <memory>
#include <utility>
#include <vector>

std::atomic<WindowsBackend *> WindowsBackend::s_hookOwner{nullptr};

namespace {

constexpr wchar_t kStartMenuIdPrefix[] = L"win-startmenu:";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"ArcadeWheel";
// Distinguishes synthetic keystrokes emitted by Wheel itself from remappers,
// macro pads, remote desktop and accessibility tools.
constexpr ULONG_PTR kOwnInjectedExtraInfo = 0x41524357ULL;

template <typename F>
auto loginWorker(F work)
{
    decltype(work()) result{};
    QEventLoop loop;
    auto *worker = QThread::create([&] { result = work(); });
    QObject::connect(worker, &QThread::finished, &loop, &QEventLoop::quit);
    worker->start();
    loop.exec(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
    worker->wait();
    delete worker;
    return result;
}

void assignError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

QString win32Error(DWORD code = GetLastError())
{
    wchar_t *buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                            FORMAT_MESSAGE_FROM_SYSTEM |
                                            FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, code, 0,
                                        reinterpret_cast<wchar_t *>(&buffer), 0, nullptr);
    QString result = length ? QString::fromWCharArray(buffer, static_cast<int>(length)).trimmed()
                            : QStringLiteral("Windows error %1").arg(code);
    if (buffer)
        LocalFree(buffer);
    return result;
}

QString nativePath(const QString &path)
{
    return QDir::toNativeSeparators(QDir::cleanPath(path));
}

QString expandEnvironmentVariables(const QString &path)
{
    const auto *input = reinterpret_cast<LPCWSTR>(path.utf16());
    const DWORD required = ExpandEnvironmentStringsW(input, nullptr, 0);
    if (!required)
        return path;
    std::vector<wchar_t> expanded(required);
    const DWORD written = ExpandEnvironmentStringsW(input, expanded.data(), required);
    return written && written <= required ? QString::fromWCharArray(expanded.data()) : path;
}

struct ShortcutInfo {
    QString target;
    QString arguments;
    QString workingDirectory;
    QString description;
    QString iconLocation;
    int iconIndex = 0;
};

bool readShortcut(const QString &shortcutPath, ShortcutInfo *info)
{
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool mustUninitialize = SUCCEEDED(comResult);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE)
        return false;

    IShellLinkW *link = nullptr;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_IShellLinkW, reinterpret_cast<void **>(&link));
    if (FAILED(result)) {
        if (mustUninitialize)
            CoUninitialize();
        return false;
    }

    IPersistFile *persistFile = nullptr;
    result = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&persistFile));
    if (SUCCEEDED(result))
        result = persistFile->Load(reinterpret_cast<LPCOLESTR>(shortcutPath.utf16()), STGM_READ);

    if (SUCCEEDED(result) && info) {
        std::array<wchar_t, 32768> target{};
        std::array<wchar_t, 32768> arguments{};
        std::array<wchar_t, 32768> workingDirectory{};
        std::array<wchar_t, 32768> description{};
        std::array<wchar_t, 32768> iconLocation{};
        int iconIndex = 0;
        WIN32_FIND_DATAW findData{};
        link->GetPath(target.data(), static_cast<int>(target.size()), &findData, SLGP_RAWPATH);
        link->GetArguments(arguments.data(), static_cast<int>(arguments.size()));
        link->GetWorkingDirectory(workingDirectory.data(), static_cast<int>(workingDirectory.size()));
        link->GetDescription(description.data(), static_cast<int>(description.size()));
        if (SUCCEEDED(link->GetIconLocation(iconLocation.data(), static_cast<int>(iconLocation.size()), &iconIndex))) {
            info->iconLocation = QString::fromWCharArray(iconLocation.data());
            info->iconIndex = iconIndex;
        }
        info->target = QString::fromWCharArray(target.data());
        info->arguments = QString::fromWCharArray(arguments.data());
        info->workingDirectory = QString::fromWCharArray(workingDirectory.data());
        info->description = QString::fromWCharArray(description.data());
    }

    if (persistFile)
        persistFile->Release();
    link->Release();
    if (mustUninitialize)
        CoUninitialize();
    return SUCCEEDED(result);
}

QString startMenuFolder(REFKNOWNFOLDERID folderId)
{
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, KF_FLAG_DEFAULT, nullptr, &path)) || !path)
        return {};
    const QString result = QString::fromWCharArray(path);
    CoTaskMemFree(path);
    return result;
}

bool samePath(const QString &first, const QString &second)
{
    return nativePath(first).compare(nativePath(second), Qt::CaseInsensitive) == 0;
}

bool createLoginShortcut(const QString &path, const QString &executable, QString *error)
{
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) {
        assignError(error, QStringLiteral("Couldn't initialize Windows shortcuts."));
        return false;
    }
    IShellLinkW *link = nullptr;
    IPersistFile *file = nullptr;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_IShellLinkW, reinterpret_cast<void **>(&link));
    const QString target = nativePath(executable);
    const QString directory = nativePath(QFileInfo(executable).absolutePath());
    const QString pending = path + QStringLiteral(".pending-%1.lnk").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (SUCCEEDED(result)) result = link->SetPath(reinterpret_cast<LPCWSTR>(target.utf16()));
    if (SUCCEEDED(result)) result = link->SetArguments(L"--background");
    if (SUCCEEDED(result)) result = link->SetWorkingDirectory(reinterpret_cast<LPCWSTR>(directory.utf16()));
    if (SUCCEEDED(result)) result = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&file));
    if (SUCCEEDED(result)) result = file->Save(reinterpret_cast<LPCOLESTR>(pending.utf16()), TRUE);
    if (file) file->Release();
    if (link) link->Release();
    if (SUCCEEDED(initialized)) CoUninitialize();
    const bool saved = SUCCEEDED(result) && QFile::rename(pending, path);
    if (!saved) {
        QFile::remove(pending);
        assignError(error, QStringLiteral("Couldn't create the Windows login shortcut: %1").arg(win32Error(static_cast<DWORD>(result))));
    }
    return saved;
}

bool installedLogin(AppInstaller::Engine::Environment environment, QJsonObject receipt,
                    bool enabled, QString *error)
{
    if (!ArcadeLink::validateNativeReceiptPaths(receipt, error)) return false;
    const QString executable = receipt.value(QStringLiteral("path")).toString();
    if (!samePath(executable, QCoreApplication::applicationFilePath())) {
        assignError(error, QStringLiteral("Change start at login from the installed copy of Arcade Wheel."));
        return false;
    }
    const QString directory = startMenuFolder(FOLDERID_Startup);
    if (directory.isEmpty()) {
        assignError(error, QStringLiteral("The Windows Startup folder is unavailable."));
        return false;
    }
    const QString path = QDir(directory).filePath(QStringLiteral("Arcade Wheel.lnk"));
    auto integration = receipt.value(QStringLiteral("integration")).toObject();
    const QString recorded = integration.value(QStringLiteral("autostart")).toString();
    if (!recorded.isEmpty() && !samePath(recorded, path)) {
        assignError(error, QStringLiteral("The receipt has an unexpected login shortcut; it was kept."));
        return false;
    }
    const bool existed = QFileInfo::exists(path);
    QString backup;
    if (existed) {
        ShortcutInfo shortcut;
        if (!readShortcut(path, &shortcut) || !samePath(shortcut.target, executable) || shortcut.arguments != QStringLiteral("--background")) {
            assignError(error, QStringLiteral("The login shortcut was changed outside Wheel; it was kept."));
            return false;
        }
        if (!enabled) {
            const QString config = WheelPaths::dirs().config;
            backup = QDir(config).filePath(QStringLiteral("startup-shortcut.backup-%1.lnk").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
            if (config.isEmpty() || !ArcadeLink::ensurePrivateDir(config) || !QFile::copy(path, backup) || !QFile::remove(path)) {
                assignError(error, QStringLiteral("Couldn't back up and remove the login shortcut."));
                return false;
            }
        }
    } else if (enabled && (!QDir().mkpath(directory) || !createLoginShortcut(path, executable, error))) return false;

    integration.insert(QStringLiteral("autostart"), enabled ? QJsonValue(path) : QJsonValue(QJsonValue::Null));
    receipt.insert(QStringLiteral("integration"), integration);
    receipt.insert(QStringLiteral("updatedAt"), ArcadeLink::nowRfc3339());
    if (!environment.receipts().write(receipt, error)) {
        if (!backup.isEmpty()) QFile::copy(backup, path);
        if (enabled && !existed) QFile::remove(path);
        return false;
    }
    // Only needed to undo a failed change.
    if (!backup.isEmpty()) QFile::remove(backup);
    // Remove the historical Run entry so the app starts exactly once.
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, kRunValue);
        RegCloseKey(key);
    }
    return true;
}

UINT modifierVirtualKey(const QString &name)
{
    const QString normalized = name.trimmed().toLower();
    if (normalized == QLatin1String("ctrl") || normalized == QLatin1String("control"))
        return VK_CONTROL;
    if (normalized == QLatin1String("shift"))
        return VK_SHIFT;
    if (normalized == QLatin1String("alt") || normalized == QLatin1String("option"))
        return VK_MENU;
    if (normalized == QLatin1String("win") || normalized == QLatin1String("windows") ||
        normalized == QLatin1String("meta"))
        return VK_LWIN;
    return 0;
}

UINT keyVirtualKey(const QString &name)
{
    const QString key = name.trimmed();
    const QString lower = key.toLower();
    static const QHash<QString, UINT> namedKeys = {
        {QStringLiteral("space"), VK_SPACE},
        {QStringLiteral("tab"), VK_TAB},
        {QStringLiteral("escape"), VK_ESCAPE},
        {QStringLiteral("esc"), VK_ESCAPE},
        {QStringLiteral("enter"), VK_RETURN},
        {QStringLiteral("return"), VK_RETURN},
        {QStringLiteral("backspace"), VK_BACK},
        {QStringLiteral("delete"), VK_DELETE},
        {QStringLiteral("del"), VK_DELETE},
        {QStringLiteral("insert"), VK_INSERT},
        {QStringLiteral("home"), VK_HOME},
        {QStringLiteral("end"), VK_END},
        {QStringLiteral("pageup"), VK_PRIOR},
        {QStringLiteral("pgup"), VK_PRIOR},
        {QStringLiteral("pagedown"), VK_NEXT},
        {QStringLiteral("pgdn"), VK_NEXT},
        {QStringLiteral("up"), VK_UP},
        {QStringLiteral("down"), VK_DOWN},
        {QStringLiteral("left"), VK_LEFT},
        {QStringLiteral("right"), VK_RIGHT},
        {QStringLiteral("capslock"), VK_CAPITAL},
        {QStringLiteral("caps lock"), VK_CAPITAL},
        {QStringLiteral("printscreen"), VK_SNAPSHOT},
        {QStringLiteral("prtsc"), VK_SNAPSHOT},
        {QStringLiteral("pause"), VK_PAUSE},
        {QStringLiteral("plus"), VK_OEM_PLUS},
        {QStringLiteral("minus"), VK_OEM_MINUS},
        {QStringLiteral("comma"), VK_OEM_COMMA},
        {QStringLiteral("period"), VK_OEM_PERIOD},
        {QStringLiteral("slash"), VK_OEM_2},
        {QStringLiteral("backslash"), VK_OEM_5},
        {QStringLiteral("semicolon"), VK_OEM_1},
        {QStringLiteral("quote"), VK_OEM_7},
        {QStringLiteral("leftbracket"), VK_OEM_4},
        {QStringLiteral("rightbracket"), VK_OEM_6},
        {QStringLiteral("backtick"), VK_OEM_3},
        {QStringLiteral("numpadenter"), VK_RETURN},
        // Qt's portable key names, as produced by the Settings shortcut recorder.
        {QStringLiteral("ins"), VK_INSERT},
        {QStringLiteral("pgdown"), VK_NEXT},
        {QStringLiteral("print"), VK_SNAPSHOT},
        {QStringLiteral("numlock"), VK_NUMLOCK},
        {QStringLiteral("scrolllock"), VK_SCROLL},
        {QStringLiteral("menu"), VK_APPS},
        {QStringLiteral("volume mute"), VK_VOLUME_MUTE},
        {QStringLiteral("volume up"), VK_VOLUME_UP},
        {QStringLiteral("volume down"), VK_VOLUME_DOWN},
        {QStringLiteral("media play"), VK_MEDIA_PLAY_PAUSE},
        {QStringLiteral("media pause"), VK_MEDIA_PLAY_PAUSE},
        {QStringLiteral("toggle media play/pause"), VK_MEDIA_PLAY_PAUSE},
        {QStringLiteral("media stop"), VK_MEDIA_STOP},
        {QStringLiteral("media next"), VK_MEDIA_NEXT_TRACK},
        {QStringLiteral("media previous"), VK_MEDIA_PREV_TRACK},
    };
    const auto it = namedKeys.constFind(lower);
    if (it != namedKeys.cend())
        return it.value();
    if (const UINT modifier = modifierVirtualKey(key))
        return modifier;

    if (lower.size() >= 2 && lower.at(0) == QLatin1Char('f')) {
        bool ok = false;
        const int functionNumber = lower.mid(1).toInt(&ok);
        if (ok && functionNumber >= 1 && functionNumber <= 24)
            return VK_F1 + static_cast<UINT>(functionNumber - 1);
    }
    if (key.size() == 1) {
        const SHORT translated = VkKeyScanW(key.at(0).toUpper().unicode());
        if (translated != -1)
            return static_cast<UINT>(translated & 0xff);
    }
    // Link's canonical names (BracketLeft, VolumeMute, Code200…) as the Windows recorder writes them.
    return static_cast<UINT>(ArcadeLink::Hotkeys::windowsVkOf(key));
}

struct ParsedTrigger {
    UINT key = 0;
    QVector<UINT> modifiers;
    QString error;
};

void addModifier(QVector<UINT> *modifiers, UINT key)
{
    if (key && !modifiers->contains(key))
        modifiers->append(key);
}

ParsedTrigger parseTrigger(const QJsonObject &trigger)
{
    ParsedTrigger parsed;
    const QString shortcut = trigger.value(QStringLiteral("shortcut")).toString().trimmed();
    const QJsonValue virtualKeyValue = trigger.value(QStringLiteral("virtualKey"));
    const QJsonValue keyCodeValue = trigger.value(QStringLiteral("keyCode"));
    if (shortcut.isEmpty() && (virtualKeyValue.isDouble() || keyCodeValue.isDouble())) {
        const int code = (virtualKeyValue.isDouble() ? virtualKeyValue : keyCodeValue).toInt();
        if (code > 0 && code <= 0xff)
            parsed.key = static_cast<UINT>(code);
    }

    const QString keyName = trigger.value(QStringLiteral("key")).toString().trimmed();
    if (!shortcut.isEmpty()) {
        const QStringList tokens = shortcut.split(QLatin1Char('+'), Qt::SkipEmptyParts);
        for (const QString &token : tokens) {
            const UINT modifier = modifierVirtualKey(token);
            if (modifier) {
                addModifier(&parsed.modifiers, modifier);
            } else if (!parsed.key) {
                if (token.trimmed().startsWith(QLatin1String("mouse"), Qt::CaseInsensitive)) {
                    parsed.error = QStringLiteral("Windows currently supports keyboard triggers; mouse buttons are unavailable.");
                    return parsed;
                }
                parsed.key = keyVirtualKey(token);
                if (!parsed.key) {
                    parsed.error = QStringLiteral("Unsupported trigger key: %1").arg(token.trimmed());
                    return parsed;
                }
            } else {
                parsed.error = QStringLiteral("Use one trigger key with optional modifiers.");
                return parsed;
            }
        }
    } else if (!parsed.key && !keyName.isEmpty()) {
        parsed.key = keyVirtualKey(keyName);
        if (!parsed.key) {
            parsed.error = QStringLiteral("Unsupported trigger key: %1").arg(keyName);
            return parsed;
        }
    }

    const QJsonValue modifiersValue = trigger.value(QStringLiteral("modifiers"));
    if (modifiersValue.isArray()) {
        for (const QJsonValue &value : modifiersValue.toArray()) {
            const UINT modifier = modifierVirtualKey(value.toString());
            if (!modifier) {
                parsed.error = QStringLiteral("Unsupported trigger modifier: %1").arg(value.toString());
                return parsed;
            }
            addModifier(&parsed.modifiers, modifier);
        }
    } else if (modifiersValue.isString() && !modifiersValue.toString().isEmpty()) {
        const UINT modifier = modifierVirtualKey(modifiersValue.toString());
        if (!modifier) {
            parsed.error = QStringLiteral("Unsupported trigger modifier: %1").arg(modifiersValue.toString());
            return parsed;
        }
        addModifier(&parsed.modifiers, modifier);
    }

    if (!parsed.key && !parsed.modifiers.isEmpty()) {
        // A single modifier can itself be a trigger key (for example, holding Ctrl).
        parsed.key = parsed.modifiers.takeLast();
    }
    if (!parsed.key) {
        parsed.error = QStringLiteral("Set a keyboard key or a shortcut such as Ctrl+Alt+Space.");
        return parsed;
    }
    parsed.modifiers.removeAll(parsed.key);
    return parsed;
}

bool keyIsDown(UINT virtualKey)
{
    return (GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0;
}

bool modifierIsDown(UINT modifier)
{
    switch (modifier) {
    case VK_CONTROL: return keyIsDown(VK_LCONTROL) || keyIsDown(VK_RCONTROL);
    case VK_SHIFT: return keyIsDown(VK_LSHIFT) || keyIsDown(VK_RSHIFT);
    case VK_MENU: return keyIsDown(VK_LMENU) || keyIsDown(VK_RMENU);
    case VK_LWIN: return keyIsDown(VK_LWIN) || keyIsDown(VK_RWIN);
    default: return keyIsDown(modifier);
    }
}

QString normalizedDisplayName(QString name)
{
    name.replace(QLatin1Char('/'), QLatin1Char('\\'));
    const QString prefix = QStringLiteral("\\\\.\\");
    if (name.startsWith(prefix, Qt::CaseInsensitive))
        name.remove(0, prefix.size());
    return name;
}

bool matchesConfiguredKey(UINT configuredKey, UINT eventKey)
{
    if (configuredKey == eventKey)
        return true;
    if (configuredKey == VK_CONTROL)
        return eventKey == VK_LCONTROL || eventKey == VK_RCONTROL;
    if (configuredKey == VK_SHIFT)
        return eventKey == VK_LSHIFT || eventKey == VK_RSHIFT;
    if (configuredKey == VK_MENU)
        return eventKey == VK_LMENU || eventKey == VK_RMENU;
    if (configuredKey == VK_LWIN)
        return eventKey == VK_LWIN || eventKey == VK_RWIN;
    return false;
}

struct ExistingWindowSearch {
    QString executable;
    HWND window = nullptr;
};

// A window a person would call the app's window: on screen, with a title, and not a dialog's owner-drawn helper,
// a tool window, a suspended Store window (cloaked) or the desktop and taskbar, which File Explorer owns.
bool isAppWindow(HWND window)
{
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || GetWindowTextLengthW(window) == 0)
        return false;
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
        return false;
    DWORD cloaked = 0;
    // A window on another virtual desktop is cloaked by the shell; showing it switches there.
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
        (cloaked & ~static_cast<DWORD>(DWM_CLOAKED_SHELL)))
        return false;
    wchar_t name[64]{};
    GetClassNameW(window, name, 64);
    return std::wcscmp(name, L"Progman") != 0 && std::wcscmp(name, L"WorkerW") != 0;
}

BOOL CALLBACK findExistingWindow(HWND window, LPARAM parameter)
{
    if (!isAppWindow(window))
        return TRUE;

    auto *search = reinterpret_cast<ExistingWindowSearch *>(parameter);
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (!processId)
        return TRUE;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process)
        return TRUE;

    std::array<wchar_t, 32768> processPath{};
    DWORD pathLength = static_cast<DWORD>(processPath.size());
    const BOOL queried = QueryFullProcessImageNameW(process, 0, processPath.data(), &pathLength);
    CloseHandle(process);
    if (!queried)
        return TRUE;

    if (QString::fromWCharArray(processPath.data(), static_cast<int>(pathLength))
            .compare(search->executable, Qt::CaseInsensitive) == 0) {
        search->window = window;
        return FALSE;
    }
    return TRUE;
}

bool raiseWindow(HWND window)
{
    if (!window)
        return false;
    if (IsIconic(window))
        ShowWindow(window, SW_RESTORE);
    else
        ShowWindow(window, SW_SHOW);
    // Windows lets only the process with the last input change the foreground window, and the wheel never takes
    // focus. An empty mouse event, which moves and clicks nothing, counts as that input.
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwExtraInfo = kOwnInjectedExtraInfo;
    SendInput(1, &input, sizeof(input));
    BringWindowToTop(window);
    SetForegroundWindow(window);
    return true;
}

class ShutdownPrivilege {
public:
    ShutdownPrivilege()
    {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &m_token))
            return;
        LUID luid{};
        if (!LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &luid))
            return;

        TOKEN_PRIVILEGES enabled{};
        enabled.PrivilegeCount = 1;
        enabled.Privileges[0].Luid = luid;
        enabled.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        DWORD previousSize = sizeof(m_previous);
        if (!AdjustTokenPrivileges(m_token, FALSE, &enabled, sizeof(m_previous), &m_previous,
                                   &previousSize) ||
            GetLastError() == ERROR_NOT_ALL_ASSIGNED)
            return;
        m_enabled = true;
    }

    ~ShutdownPrivilege()
    {
        if (m_enabled)
            AdjustTokenPrivileges(m_token, FALSE, &m_previous, 0, nullptr, nullptr);
        if (m_token)
            CloseHandle(m_token);
    }

    bool enabled() const { return m_enabled; }

private:
    HANDLE m_token = nullptr;
    TOKEN_PRIVILEGES m_previous{};
    bool m_enabled = false;
};

bool sendKeyboardChord(const QVector<UINT> &keys)
{
    QVector<INPUT> inputs;
    inputs.reserve(keys.size() * 2);
    for (UINT key : keys) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = static_cast<WORD>(key);
        input.ki.dwExtraInfo = kOwnInjectedExtraInfo;
        inputs.append(input);
    }
    for (auto it = keys.crbegin(); it != keys.crend(); ++it) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = static_cast<WORD>(*it);
        input.ki.dwFlags = KEYEVENTF_KEYUP;
        input.ki.dwExtraInfo = kOwnInjectedExtraInfo;
        inputs.append(input);
    }
    return SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT)) ==
           static_cast<UINT>(inputs.size());
}

QString shellIconCachePath(const QString &path, const ShortcutInfo &shortcut)
{
    const QString cacheRoot = WheelPaths::cacheDir();
    if (cacheRoot.isEmpty())
        return {};

    const QFileInfo shortcutInfo(path);
    const QString resolvedIcon = expandEnvironmentVariables(shortcut.iconLocation).trimmed();
    const QString resolvedTarget = expandEnvironmentVariables(shortcut.target).trimmed();
    QByteArray fingerprint("v2:");
    fingerprint += shortcutInfo.absoluteFilePath().toCaseFolded().toUtf8();
    fingerprint += QByteArray::number(shortcutInfo.lastModified().toMSecsSinceEpoch());
    fingerprint += QByteArray::number(shortcutInfo.size());
    if (!resolvedIcon.isEmpty()) {
        const QFileInfo iconFile(resolvedIcon);
        fingerprint += '|';
        fingerprint += resolvedIcon.toCaseFolded().toUtf8();
        fingerprint += '#';
        fingerprint += QByteArray::number(shortcut.iconIndex);
        fingerprint += ':';
        fingerprint += QByteArray::number(iconFile.lastModified().toMSecsSinceEpoch());
    }
    if (!resolvedTarget.isEmpty()) {
        const QFileInfo targetFile(resolvedTarget);
        fingerprint += '|';
        fingerprint += resolvedTarget.toCaseFolded().toUtf8();
        fingerprint += ':';
        fingerprint += QByteArray::number(targetFile.lastModified().toMSecsSinceEpoch());
        fingerprint += ':';
        fingerprint += QByteArray::number(targetFile.size());
    }
    const QString directoryPath = QDir(cacheRoot).filePath(QStringLiteral("windows-icons"));
    QDir directory;
    if (!directory.mkpath(directoryPath))
        return {};
    const QString filename = QString::fromLatin1(
                                 QCryptographicHash::hash(fingerprint, QCryptographicHash::Sha256).toHex()) +
                             QStringLiteral(".png");
    return QDir(directoryPath).filePath(filename);
}

bool hasVisiblePixels(const QImage &image)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0)
        return false;
    const QImage rgba = image.format() == QImage::Format_ARGB32 ? image : image.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < rgba.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(rgba.constScanLine(y));
        for (int x = 0; x < rgba.width(); ++x) {
            if (qAlpha(row[x]) > 0)
                return true;
        }
    }
    return false;
}

QImage imageFromHBitmap(HBITMAP bitmap)
{
    if (!bitmap)
        return {};
    BITMAP info{};
    if (!GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0)
        return {};

    const int width = info.bmWidth;
    const int height = info.bmHeight;
    QImage result(width, height, QImage::Format_ARGB32);
    result.fill(Qt::transparent);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC dc = GetDC(nullptr);
    const int rows = dc ? GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), result.bits(), &bmi, DIB_RGB_COLORS) : 0;
    if (dc)
        ReleaseDC(nullptr, dc);
    if (!rows)
        return {};
    return hasVisiblePixels(result) ? result : QImage();
}

QImage imageFromHIcon(HICON hicon, int fallbackSize)
{
    if (!hicon)
        return {};
    QImage image = QImage::fromHICON(hicon);
    if (hasVisiblePixels(image)) {
        DestroyIcon(hicon);
        return image;
    }

    // Fallback for legacy mask icons when QImage::fromHICON leaves an empty image.
    const int size = qBound(32, fallbackSize, 256);
    HDC screenDc = GetDC(nullptr);
    HDC memoryDc = screenDc ? CreateCompatibleDC(screenDc) : nullptr;
    BITMAPINFO bitmapInfo{};
    bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmapInfo.bmiHeader.biWidth = size;
    bitmapInfo.bmiHeader.biHeight = -size;
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;
    void *pixels = nullptr;
    HBITMAP bitmap = memoryDc ? CreateDIBSection(screenDc, &bitmapInfo, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    HGDIOBJ oldBitmap = bitmap ? SelectObject(memoryDc, bitmap) : nullptr;
    if (bitmap && pixels) {
        std::memset(pixels, 0, static_cast<size_t>(size) * static_cast<size_t>(size) * 4);
        DrawIconEx(memoryDc, 0, 0, hicon, size, size, 0, nullptr, DI_NORMAL);
        QImage drawn(static_cast<const uchar *>(pixels), size, size, size * 4, QImage::Format_ARGB32);
        image = drawn.copy();
    }
    if (oldBitmap)
        SelectObject(memoryDc, oldBitmap);
    if (bitmap)
        DeleteObject(bitmap);
    if (memoryDc)
        DeleteDC(memoryDc);
    if (screenDc)
        ReleaseDC(nullptr, screenDc);
    DestroyIcon(hicon);
    return hasVisiblePixels(image) ? image : QImage();
}

// Crops excessive transparent margins that SHIL_JUMBO (256x256) adds when a small icon
// (e.g. 32x32 or 48x48) is placed into the top-left corner of a 256x256 slot.
QImage cropJumboCornerPadding(const QImage &image)
{
    if (image.isNull() || image.width() < 128 || image.height() < 128)
        return image;
    const QImage rgba = image.format() == QImage::Format_ARGB32 ? image : image.convertToFormat(QImage::Format_ARGB32);
    int maxX = -1;
    int maxY = -1;
    for (int y = 0; y < rgba.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(rgba.constScanLine(y));
        for (int x = 0; x < rgba.width(); ++x) {
            if (qAlpha(row[x]) > 8) {
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < 0 || maxY < 0)
        return image;
    const int contentExtent = qMax(maxX + 1, maxY + 1);
    if (contentExtent <= image.width() / 2) {
        const int side = qBound(32, contentExtent, qMin(image.width(), image.height()));
        return rgba.copy(0, 0, side, side);
    }
    return image;
}

QImage extractIconFromResource(const QString &filePath, int iconIndex, int desiredSize)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath))
        return {};
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg") ||
        suffix == QLatin1String("bmp") || suffix == QLatin1String("webp")) {
        QImage loaded(filePath);
        return hasVisiblePixels(loaded) ? loaded : QImage();
    }

    const QString native = nativePath(filePath);
    for (int size : {desiredSize, 64, 48, 32}) {
        HICON hicon = nullptr;
        UINT iconId = 0;
        const UINT count = PrivateExtractIconsW(reinterpret_cast<LPCWSTR>(native.utf16()), iconIndex, size, size,
                                                &hicon, &iconId, 1, LR_DEFAULTCOLOR);
        if (count > 0 && count != static_cast<UINT>(-1) && hicon) {
            QImage extracted = imageFromHIcon(hicon, size);
            if (!extracted.isNull())
                return extracted;
        } else if (hicon) {
            DestroyIcon(hicon);
        }
    }
    return {};
}

QImage extractIconFromShellItem(const QString &filePath, int desiredSize)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath))
        return {};
    const QString native = nativePath(filePath);
    IShellItemImageFactory *factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(native.utf16()), nullptr,
                                           IID_IShellItemImageFactory, reinterpret_cast<void **>(&factory))) ||
        !factory) {
        return {};
    }
    HBITMAP hbitmap = nullptr;
    const SIZE size{desiredSize, desiredSize};
    const HRESULT hr = factory->GetImage(size, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbitmap);
    factory->Release();
    if (FAILED(hr) || !hbitmap)
        return {};
    QImage image = imageFromHBitmap(hbitmap);
    DeleteObject(hbitmap);
    return cropJumboCornerPadding(image);
}

QImage extractIconFromSystemImageList(const QString &filePath)
{
    if (filePath.isEmpty())
        return {};
    const QString native = nativePath(filePath);
    SHFILEINFOW sfi{};
    if (!SHGetFileInfoW(reinterpret_cast<LPCWSTR>(native.utf16()), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX))
        return {};

    // ILD_TRANSPARENT without an overlay mask omits the Windows shortcut-arrow overlay.
    for (int listKind : {SHIL_JUMBO, SHIL_EXTRALARGE}) {
        IImageList *imageList = nullptr;
        if (FAILED(SHGetImageList(listKind, IID_IImageList, reinterpret_cast<void **>(&imageList))) || !imageList)
            continue;
        HICON hicon = nullptr;
        const HRESULT hr = imageList->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &hicon);
        imageList->Release();
        if (SUCCEEDED(hr) && hicon) {
            QImage image = cropJumboCornerPadding(imageFromHIcon(hicon, listKind == SHIL_JUMBO ? 256 : 48));
            if (!image.isNull())
                return image;
        }
    }
    return {};
}

QString shellIconCacheFile(const QString &path, const ShortcutInfo &shortcut)
{
    const QString cachePath = shellIconCachePath(path, shortcut);
    if (cachePath.isEmpty())
        return {};
    if (QFileInfo::exists(cachePath))
        return cachePath;

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool mustUninitialize = SUCCEEDED(comResult);

    constexpr int targetSize = 128;
    QImage iconImage;

    // 1. Explicit shortcut IconLocation (custom .ico, .dll resource, or .exe icon index).
    const QString iconLocation = expandEnvironmentVariables(shortcut.iconLocation).trimmed();
    if (!iconLocation.isEmpty())
        iconImage = extractIconFromResource(iconLocation, shortcut.iconIndex, targetSize);

    // 2. Resolved shortcut target (.exe / document) — avoids the .lnk shortcut-arrow overlay.
    const QString target = expandEnvironmentVariables(shortcut.target).trimmed();
    if (iconImage.isNull() && !target.isEmpty() && QFileInfo::exists(target)) {
        iconImage = extractIconFromResource(target, 0, targetSize);
        if (iconImage.isNull())
            iconImage = extractIconFromShellItem(target, targetSize);
        if (iconImage.isNull())
            iconImage = extractIconFromSystemImageList(target);
    }

    // 3. Fallback for shell-only shortcuts (e.g. Store/UWP links with no filesystem target):
    //    system image list with ILD_TRANSPARENT omits the shortcut-arrow overlay.
    if (iconImage.isNull())
        iconImage = extractIconFromSystemImageList(path);

    if (mustUninitialize)
        CoUninitialize();
    if (iconImage.isNull())
        return {};
    if (iconImage.width() > targetSize || iconImage.height() > targetSize)
        iconImage = iconImage.scaled(targetSize, targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return iconImage.save(cachePath, "PNG") ? cachePath : QString();
}

QString appRunCommand()
{
    const QString executable = nativePath(QCoreApplication::applicationFilePath());
    return QStringLiteral("\"%1\" --background").arg(executable);
}

} // namespace

WindowsBackend::WindowsBackend(QObject *parent)
    : PlatformBackend(parent)
{
    // Qt normally establishes process DPI awareness from its Windows manifest. This also
    // covers builds without that manifest, and safely does nothing if awareness is set already.
    using SetDpiContext = BOOL(WINAPI *)(HANDLE);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto setDpiContext = user32 ? reinterpret_cast<SetDpiContext>(
                                            GetProcAddress(user32, "SetProcessDpiAwarenessContext"))
                                      : nullptr;
    if (setDpiContext)
        setDpiContext(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));
}

WindowsBackend::~WindowsBackend()
{
    stopHookThread();
}

QString WindowsBackend::name() const
{
    return QStringLiteral("Windows");
}

QJsonObject WindowsBackend::shortcutRegistration() const
{
    if (m_hookThreadId != 0) return {{"applied", true}, {"via", "native"}};
    return {{"applied", false}, {"via", "native"}, {"hint", "Couldn't register the global keyboard trigger. Choose another shortcut."}};
}

QString WindowsBackend::shortcutValidationError(const QString &shortcut) const
{
    return parseTrigger(QJsonObject{{QStringLiteral("shortcut"), shortcut}}).error;
}

void WindowsBackend::configureTrigger(const QJsonObject &trigger)
{
    stopHookThread();
    // Replacing the trigger mid-hold must not run the current selection. Queue
    // the cancel so it arrives after any edge the hook thread already posted.
    if (m_triggerDown.exchange(false, std::memory_order_acq_rel))
        QMetaObject::invokeMethod(this, [this] { emit triggerCancelled(); }, Qt::QueuedConnection);

    // Link 1.4 (SPEC 8.5): an empty shortcut is no trigger (another Arcade app took it, or it was cleared).
    if (trigger.contains(QStringLiteral("shortcut")) && trigger.value(QStringLiteral("shortcut")).toString().trimmed().isEmpty()) {
        emit triggerStatusChanged(QStringLiteral("No global shortcut"));
        return;
    }
    const ParsedTrigger parsed = parseTrigger(trigger);
    if (!parsed.error.isEmpty()) {
        emit triggerStatusChanged(parsed.error);
        return;
    }

    m_swallowEscape = false;
    m_triggerVirtualKey = parsed.key;
    m_requiredModifiers = parsed.modifiers;
    s_hookOwner = this;
    // This is a passive low-level hook: every event is passed to Windows unchanged.
    // Consequently a trigger such as Caps Lock still toggles Caps Lock. The configured
    // hold threshold can choose when the wheel opens, but Windows tap behavior cannot be
    // deferred and replayed without suppressing the original key event.
    struct HookStart {
        DWORD error = ERROR_SUCCESS;
        DWORD threadId = 0;
    };
    std::promise<HookStart> started;
    std::future<HookStart> startResult = started.get_future();
    m_hookThread = std::thread([started = std::move(started)]() mutable {
        MSG message;
        // Create this thread's message queue first so a WM_QUIT posted by
        // stopHookThread() can never be lost.
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        const HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHookProc,
                                             GetModuleHandleW(nullptr), 0);
        started.set_value({hook ? DWORD(ERROR_SUCCESS) : GetLastError(), GetCurrentThreadId()});
        if (!hook)
            return;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        }
        UnhookWindowsHookEx(hook);
    });
    const HookStart start = startResult.get();
    if (start.error != ERROR_SUCCESS) {
        m_hookThread.join();
        s_hookOwner = nullptr;
        emit triggerStatusChanged(QStringLiteral("Couldn't register the global keyboard trigger: %1")
                                      .arg(win32Error(start.error)));
        return;
    }
    m_hookThreadId = start.threadId;

    // Settings treats a status beginning with "Ready" as a working trigger.
    QString shortcut = trigger.value(QStringLiteral("shortcut")).toString().trimmed();
    if (shortcut.isEmpty())
        shortcut = QStringLiteral("the shortcut");
    emit triggerStatusChanged(QStringLiteral("Ready · hold %1 to open").arg(shortcut));
}

bool WindowsBackend::prepareOverlay(QQuickWindow *window, QString *error)
{
    if (!window) {
        assignError(error, QStringLiteral("The overlay window is unavailable."));
        return false;
    }

    // Calling setFlags() on a live, visible Qt Quick window on Windows forces
    // native HWND/RHI surface recreation mid-animation. Configure flags once
    // before the overlay is mapped; on subsequent opens only reassert topmost.
    const bool firstPrepare = m_preparedOverlay != window;
    if (firstPrepare) {
        window->setFlags(Qt::Window | Qt::FramelessWindowHint | Qt::Tool |
                         Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
        window->setColor(Qt::transparent);
    }
    const HWND handle = reinterpret_cast<HWND>(window->winId());
    if (!handle) {
        assignError(error, QStringLiteral("Windows did not create the overlay window."));
        return false;
    }

    if (firstPrepare || m_preparedHwnd != handle) {
        const LONG_PTR oldStyle = GetWindowLongPtrW(handle, GWL_EXSTYLE);
        const LONG_PTR newStyle = oldStyle | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        if (newStyle != oldStyle) {
            SetLastError(ERROR_SUCCESS);
            const LONG_PTR previousStyle = SetWindowLongPtrW(handle, GWL_EXSTYLE, newStyle);
            if (!previousStyle && GetLastError() != ERROR_SUCCESS) {
                assignError(error, QStringLiteral("Couldn't set overlay window styles: %1").arg(win32Error()));
                return false;
            }
        }
        m_preparedOverlay = window;
        m_preparedHwnd = handle;
    }
    if (!SetWindowPos(handle, HWND_TOPMOST, 0, 0, 0, 0,
                      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER)) {
        assignError(error, QStringLiteral("Couldn't keep the overlay above desktop windows: %1")
                               .arg(win32Error()));
        return false;
    }
    if (error)
        error->clear();
    return true;
}

void WindowsBackend::setOverlayOpen(bool open)
{
    m_overlayOpen.store(open, std::memory_order_release);
}

QPointF WindowsBackend::cursorPosition() const
{
    POINT point{};
    if (!GetCursorPos(&point))
        return {};

    const HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (monitor && GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO *>(&monitorInfo))) {
        const QString deviceName = QString::fromWCharArray(monitorInfo.szDevice);
        for (QScreen *screen : QGuiApplication::screens()) {
            if (normalizedDisplayName(screen->name()).compare(normalizedDisplayName(deviceName), Qt::CaseInsensitive) != 0)
                continue;
            const qreal ratio = screen->devicePixelRatio();
            const QRect geometry = screen->geometry();
            return QPointF(geometry.x() + (point.x - monitorInfo.rcMonitor.left) / ratio,
                           geometry.y() + (point.y - monitorInfo.rcMonitor.top) / ratio);
        }
    }

    // This fallback is useful on systems where Qt does not expose the native display name.
    return QPointF(point.x, point.y);
}

bool WindowsBackend::movePointer(const QPointF &position)
{
    // The wheel opens at the screen center. Move the pointer there as well so
    // selection starts in the cancel zone instead of at the old cursor position.
    QScreen *screen = QGuiApplication::screenAt(position.toPoint());
    if (!screen)
        return false;
    QCursor::setPos(screen, position.toPoint());
    return true;
}

QVector<DiscoveredApplication> WindowsBackend::applications() const
{
    QVector<DiscoveredApplication> result;
    QStringList folders;
    const QString userStartMenu = startMenuFolder(FOLDERID_Programs);
    const QString commonStartMenu = startMenuFolder(FOLDERID_CommonPrograms);
    if (!userStartMenu.isEmpty())
        folders.append(userStartMenu);
    if (!commonStartMenu.isEmpty() && commonStartMenu != userStartMenu)
        folders.append(commonStartMenu);

    QSet<QString> visited;
    for (const QString &folder : folders) {
        QDirIterator iterator(folder, QStringList{QStringLiteral("*.lnk")}, QDir::Files,
                              QDirIterator::Subdirectories);
        while (iterator.hasNext()) {
            const QString path = QDir::cleanPath(iterator.next());
            const QString normalizedPath = path.toCaseFolded();
            if (visited.contains(normalizedPath))
                continue;
            visited.insert(normalizedPath);

            ShortcutInfo shortcut;
            readShortcut(path, &shortcut);
            const QFileInfo fileInfo(path);
            DiscoveredApplication app;
            app.id = QStringLiteral("win-startmenu:") + path;
            app.name = fileInfo.completeBaseName();
            app.description = shortcut.description.isEmpty()
                                  ? QFileInfo(shortcut.target).fileName()
                                  : shortcut.description;
            app.icon = shellIconCacheFile(path, shortcut);
            result.append(std::move(app));
        }
    }

    std::sort(result.begin(), result.end(), [](const DiscoveredApplication &left, const DiscoveredApplication &right) {
        return left.name.compare(right.name, Qt::CaseInsensitive) < 0;
    });
    return result;
}

bool WindowsBackend::launchApplication(const QString &id, bool focusExisting, QString *error)
{
    if (!id.startsWith(QString::fromWCharArray(kStartMenuIdPrefix), Qt::CaseInsensitive)) {
        assignError(error, QStringLiteral("This application does not have a Windows Start Menu entry."));
        return false;
    }

    const QString shortcutPath = id.mid(static_cast<int>(std::wcslen(kStartMenuIdPrefix)));
    if (!QFileInfo::exists(shortcutPath)) {
        assignError(error, QStringLiteral("The Start Menu shortcut is no longer available."));
        return false;
    }

    ShortcutInfo shortcut;
    if (focusExisting && readShortcut(shortcutPath, &shortcut) && !shortcut.target.isEmpty()) {
        ExistingWindowSearch search{nativePath(expandEnvironmentVariables(shortcut.target)), nullptr};
        EnumWindows(findExistingWindow, reinterpret_cast<LPARAM>(&search));
        if (search.window) {
            raiseWindow(search.window);
            if (error)
                error->clear();
            return true;
        }
    }

    const QString nativeShortcut = nativePath(shortcutPath);
    const HINSTANCE result = ShellExecuteW(nullptr, L"open",
                                           reinterpret_cast<LPCWSTR>(nativeShortcut.utf16()),
                                           nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        assignError(error, QStringLiteral("Couldn't launch %1 (Windows shell error %2).")
                               .arg(QFileInfo(shortcutPath).completeBaseName())
                               .arg(reinterpret_cast<INT_PTR>(result)));
        return false;
    }
    if (error)
        error->clear();
    return true;
}

bool WindowsBackend::performSystemAction(const QString &id, QString *error)
{
    bool succeeded = false;
    if (id == QLatin1String("lock")) {
        succeeded = LockWorkStation();
    } else if (id == QLatin1String("suspend")) {
        succeeded = SetSuspendState(FALSE, FALSE, FALSE);
    } else if (id == QLatin1String("hibernate")) {
        succeeded = SetSuspendState(TRUE, FALSE, FALSE);
    } else if (id == QLatin1String("logout")) {
        succeeded = ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_APPLICATION |
                                                  SHTDN_REASON_FLAG_USER_DEFINED);
    } else if (id == QLatin1String("poweroff")) {
        ShutdownPrivilege privilege;
        if (!privilege.enabled()) {
            assignError(error, QStringLiteral("Windows did not grant this process shutdown permission."));
            return false;
        }
        succeeded = ExitWindowsEx(EWX_POWEROFF | EWX_SHUTDOWN,
                                  SHTDN_REASON_MAJOR_APPLICATION |
                                      SHTDN_REASON_FLAG_USER_DEFINED);
    } else if (id == QLatin1String("reboot")) {
        ShutdownPrivilege privilege;
        if (!privilege.enabled()) {
            assignError(error, QStringLiteral("Windows did not grant this process shutdown permission."));
            return false;
        }
        succeeded = ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_MAJOR_APPLICATION |
                                                  SHTDN_REASON_FLAG_USER_DEFINED);
    } else if (id == QLatin1String("screenshot")) {
        succeeded = sendKeyboardChord({VK_LWIN, VK_SHIFT, 'S'});
    } else if (id == QLatin1String("media:play-pause")) {
        succeeded = sendKeyboardChord({VK_MEDIA_PLAY_PAUSE});
    } else if (id == QLatin1String("media:next")) {
        succeeded = sendKeyboardChord({VK_MEDIA_NEXT_TRACK});
    } else if (id == QLatin1String("media:previous")) {
        succeeded = sendKeyboardChord({VK_MEDIA_PREV_TRACK});
    } else if (id == QLatin1String("media:stop")) {
        succeeded = sendKeyboardChord({VK_MEDIA_STOP});
    } else if (id == QLatin1String("media:volume-up")) {
        succeeded = sendKeyboardChord({VK_VOLUME_UP});
    } else if (id == QLatin1String("media:volume-down")) {
        succeeded = sendKeyboardChord({VK_VOLUME_DOWN});
    } else if (id == QLatin1String("media:mute")) {
        succeeded = sendKeyboardChord({VK_VOLUME_MUTE});
    } else if (id.startsWith(QLatin1String("desktop:"))) {
        assignError(error, QStringLiteral("Windows does not provide a stable public API for this desktop action."));
        return false;
    } else {
        assignError(error, QStringLiteral("System action '%1' is not supported by the Windows backend.").arg(id));
        return false;
    }

    if (!succeeded) {
        assignError(error, QStringLiteral("Windows couldn't perform '%1': %2").arg(id, win32Error()));
        return false;
    }
    if (error)
        error->clear();
    return true;
}

bool WindowsBackend::setStartOnLogin(bool enabled, QString *error)
{
    if (QThread::currentThread() == thread()) {
        const auto result = loginWorker([&] {
            QString message;
            const bool ok = setStartOnLogin(enabled, &message);
            return std::make_pair(ok, message);
        });
        assignError(error, result.second);
        return result.first;
    }
    AppInstaller::Engine::Environment environment;
    QJsonObject receipt;
    if (!AppInstaller::Engine::Environment::discover(&environment, error) || !environment.receipts().read(ArcadeLink::Ids::Wheel, &receipt, error)) return false;
    if (!receipt.isEmpty()) return installedLogin(environment, receipt, enabled, error);
    if (enabled) {
        const QString executable = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        const QString temporary = QFileInfo(QDir::tempPath()).canonicalFilePath();
        if (executable.isEmpty() || !QFileInfo(executable).isExecutable()) {
            assignError(error, QStringLiteral("The Arcade Wheel executable couldn't be located."));
            return false;
        }
        if (!temporary.isEmpty() && (executable.compare(temporary, Qt::CaseInsensitive) == 0 ||
                                     executable.startsWith(temporary + QDir::separator(), Qt::CaseInsensitive))) {
            assignError(error, QStringLiteral("Move Arcade Wheel out of the temporary directory before enabling start on login."));
            return false;
        }
    }
    HKEY key = nullptr;
    const LSTATUS openResult = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr,
                                               REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
                                               &key, nullptr);
    if (openResult != ERROR_SUCCESS) {
        assignError(error, QStringLiteral("Couldn't open the Windows login settings: %1")
                               .arg(win32Error(static_cast<DWORD>(openResult))));
        return false;
    }

    LSTATUS result = ERROR_SUCCESS;
    if (enabled) {
        const QString command = appRunCommand();
        const DWORD byteCount = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
        result = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                                reinterpret_cast<const BYTE *>(command.utf16()), byteCount);
    } else {
        result = RegDeleteValueW(key, kRunValue);
        if (result == ERROR_FILE_NOT_FOUND)
            result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) {
        assignError(error, QStringLiteral("Couldn't update Windows start-on-login: %1")
                               .arg(win32Error(static_cast<DWORD>(result))));
        return false;
    }
    if (error)
        error->clear();
    return true;
}

bool WindowsBackend::startOnLogin() const
{
    if (QThread::currentThread() == thread()) return loginWorker([&] { return startOnLogin(); });
    AppInstaller::Engine::Environment environment;
    QJsonObject receipt;
    if (AppInstaller::Engine::Environment::discover(&environment) && environment.receipts().read(ArcadeLink::Ids::Wheel, &receipt) && !receipt.isEmpty()) {
        const QString executable = receipt.value(QStringLiteral("path")).toString();
        if (!samePath(executable, QCoreApplication::applicationFilePath())) return false;
        const QString startup = receipt.value(QStringLiteral("integration")).toObject().value(QStringLiteral("autostart")).toString();
        ShortcutInfo shortcut;
        if (!startup.isEmpty() && readShortcut(startup, &shortcut) && samePath(shortcut.target, executable) && shortcut.arguments == QStringLiteral("--background")) return true;
    }
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    const LSTATUS result = RegQueryValueExW(key, kRunValue, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

void WindowsBackend::stopHookThread()
{
    if (m_hookThread.joinable()) {
        if (m_hookThreadId)
            PostThreadMessageW(m_hookThreadId, WM_QUIT, 0, 0);
        m_hookThread.join();
    }
    m_hookThreadId = 0;
    WindowsBackend *self = this;
    s_hookOwner.compare_exchange_strong(self, nullptr);
}

bool WindowsBackend::hasRequiredModifiers() const
{
    for (UINT modifier : m_requiredModifiers) {
        if (!modifierIsDown(modifier))
            return false;
    }
    return true;
}

bool WindowsBackend::isRequiredModifierKey(UINT virtualKey) const
{
    for (UINT modifier : m_requiredModifiers) {
        if (matchesConfiguredKey(modifier, virtualKey))
            return true;
    }
    return false;
}

LRESULT CALLBACK WindowsBackend::keyboardHookProc(int code, WPARAM message, LPARAM data)
{
    // Runs on the hook thread. Signals are delivered to the GUI thread queued.
    WindowsBackend *owner = s_hookOwner.load();
    if (code >= 0 && owner && data) {
        const auto *keyEvent = reinterpret_cast<const KBDLLHOOKSTRUCT *>(data);
        const bool ownInjected = (keyEvent->flags & LLKHF_INJECTED) != 0 &&
                                 keyEvent->dwExtraInfo == kOwnInjectedExtraInfo;
        if (!ownInjected) {
            const bool keyDown = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            const bool keyUp = message == WM_KEYUP || message == WM_SYSKEYUP;
            // The overlay is WS_EX_NOACTIVATE so Qt never receives Escape directly.
            if (keyDown && keyEvent->vkCode == VK_ESCAPE &&
                owner->m_overlayOpen.load(std::memory_order_acquire)) {
                owner->m_triggerDown.store(false, std::memory_order_release);
                owner->m_overlayOpen.store(false, std::memory_order_release);
                owner->m_swallowEscape = true;
                emit owner->triggerCancelled();
                return 1;
            }
            // The rest of that key press is the wheel's too, not the app's underneath.
            if (keyEvent->vkCode == VK_ESCAPE && owner->m_swallowEscape) {
                if (keyUp)
                    owner->m_swallowEscape = false;
                return 1;
            }
            if (keyDown && matchesConfiguredKey(owner->m_triggerVirtualKey, keyEvent->vkCode) &&
                !owner->m_triggerDown.load(std::memory_order_acquire) && owner->hasRequiredModifiers()) {
                owner->m_triggerDown.store(true, std::memory_order_release);
                emit owner->triggerPressed();
            } else if (keyUp && owner->m_triggerDown.load(std::memory_order_acquire) &&
                       (matchesConfiguredKey(owner->m_triggerVirtualKey, keyEvent->vkCode) ||
                        owner->isRequiredModifierKey(keyEvent->vkCode))) {
                owner->m_triggerDown.store(false, std::memory_order_release);
                emit owner->triggerReleased();
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

#endif // Q_OS_WIN
