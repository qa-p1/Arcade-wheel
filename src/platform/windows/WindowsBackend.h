#pragma once

#include "../PlatformBackend.h"

#include <QPointer>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>

#include <atomic>
#include <thread>
#endif

class WindowsBackend final : public PlatformBackend {
    Q_OBJECT
public:
    explicit WindowsBackend(QObject *parent = nullptr);
    ~WindowsBackend() override;

    QString name() const override;
    QJsonObject shortcutRegistration() const override;
    void configureTrigger(const QJsonObject &trigger) override;
    bool prepareOverlay(QQuickWindow *window, QString *error) override;
    void setOverlayOpen(bool open) override;
    bool supportsDesktopActions() const override { return false; }
    QPointF cursorPosition() const override;
    bool movePointer(const QPointF &position) override;
    QString shortcutValidationError(const QString &shortcut) const override;
    QVector<DiscoveredApplication> applications() const override;
    bool launchApplication(const QString &id, bool focusExisting, QString *error) override;
    bool performSystemAction(const QString &id, QString *error) override;
    bool setStartOnLogin(bool enabled, QString *error) override;
    bool startOnLogin() const override;

private:
#ifdef Q_OS_WIN
    static LRESULT CALLBACK keyboardHookProc(int code, WPARAM message, LPARAM data);
    bool hasRequiredModifiers() const;
    bool isRequiredModifierKey(UINT virtualKey) const;
    void stopHookThread();

    // The low-level hook runs on its own thread with its own message loop.
    // Windows silently removes a hook whose thread stalls past
    // LowLevelHooksTimeout, so it must never share the GUI thread.
    std::thread m_hookThread;
    DWORD m_hookThreadId = 0;
    // Written only while the hook thread is stopped; read by it while running.
    UINT m_triggerVirtualKey = 0;
    QVector<UINT> m_requiredModifiers;
    // Shared between the hook thread and GUI thread.
    std::atomic<bool> m_triggerDown{false};
    std::atomic<bool> m_overlayOpen{false};
    bool m_swallowEscape = false; // hook thread only, while it runs
    QPointer<QQuickWindow> m_preparedOverlay;
    HWND m_preparedHwnd = nullptr;
    static std::atomic<WindowsBackend *> s_hookOwner;
#endif
};
