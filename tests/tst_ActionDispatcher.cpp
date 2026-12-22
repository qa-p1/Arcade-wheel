#include "actions/ActionDispatcher.h"

#include <QDir>
#include <QFileInfo>
#include <QQuickWindow>
#include <QTemporaryFile>
#include <QtTest>

class FakePlatformBackend final : public PlatformBackend {
public:
    QString name() const override { return QStringLiteral("fake"); }
    void configureTrigger(const QJsonObject &) override {}
    bool prepareOverlay(QQuickWindow *, QString *) override { return true; }
    QPointF cursorPosition() const override { return {}; }
    QVector<DiscoveredApplication> applications() const override { return availableApplications; }

    bool launchApplication(const QString &id, bool focusExisting, QString *error) override
    {
        ++launchCalls;
        launchedId = id;
        lastFocusExisting = focusExisting;
        if (!launchResult && error)
            *error = QStringLiteral("Platform rejected launch");
        return launchResult;
    }

    bool performSystemAction(const QString &id, QString *) override
    {
        ++systemActionCalls;
        lastSystemAction = id;
        return systemActionResult;
    }

    bool setStartOnLogin(bool, QString *) override { return true; }
    bool startOnLogin() const override { return false; }
    bool supportsDesktopActions() const override { return desktopActionsSupported; }

    QVector<DiscoveredApplication> availableApplications;
    int launchCalls = 0;
    int systemActionCalls = 0;
    QString launchedId;
    QString lastSystemAction;
    bool lastFocusExisting = false;
    bool launchResult = true;
    bool systemActionResult = true;
    bool desktopActionsSupported = true;
};

class ActionDispatcherTest final : public QObject {
    Q_OBJECT

private slots:
    void unavailableReasonsAreReported()
    {
        FakePlatformBackend backend;
        ActionDispatcher dispatcher(&backend);

        QCOMPARE(dispatcher.unavailableReason({{QStringLiteral("type"), QStringLiteral("none")}}),
                 QStringLiteral("Choose an action"));
        QCOMPARE(dispatcher.unavailableReason(
                     {{QStringLiteral("type"), QStringLiteral("application")},
                      {QStringLiteral("payload"), QJsonObject{{QStringLiteral("desktopId"), QStringLiteral("missing.desktop")}}}}),
                 QStringLiteral("Application is not installed"));
        QCOMPARE(dispatcher.unavailableReason(
                     {{QStringLiteral("type"), QStringLiteral("command")},
                      {QStringLiteral("payload"), QJsonObject{{QStringLiteral("command"), QStringLiteral("   ")}}}}),
                 QStringLiteral("Command is empty"));
        QCOMPARE(dispatcher.unavailableReason(
                     {{QStringLiteral("type"), QStringLiteral("plugin")},
                      {QStringLiteral("payload"), QJsonObject{}}}),
                 QStringLiteral("Provider is unavailable"));
        QCOMPARE(dispatcher.unavailableReason({{QStringLiteral("type"), QStringLiteral("unsupported")}}),
                 QStringLiteral("Unknown action type"));
    }

    void homeShorthandWorksInFilesAndCommands()
    {
        FakePlatformBackend backend;
        ActionDispatcher dispatcher(&backend);
        const auto reason = [&](const char *type, const char *key, const QString &value) {
            return dispatcher.unavailableReason({{QStringLiteral("type"), QString::fromLatin1(type)},
                                                 {QStringLiteral("payload"), QJsonObject{{QString::fromLatin1(key), value}}}});
        };
        QCOMPARE(reason("file", "path", QStringLiteral("~")), QString());
        QCOMPARE(reason("file", "path", QStringLiteral("~/no-such-file-for-arcade-wheel")), QStringLiteral("File or folder is missing"));
        QTemporaryFile script(QDir::homePath() + QStringLiteral("/arcade-wheel-XXXXXX.exe"));
        QVERIFY(script.open());
        QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QString typed = QStringLiteral("~/") + QFileInfo(script.fileName()).fileName();
        QCOMPARE(reason("command", "command", typed + QStringLiteral(" --flag")), QString());
        QCOMPARE(reason("file", "path", typed), QString());
        QCOMPARE(reason("command", "command", QStringLiteral("~/no-such-program-for-arcade-wheel")), QStringLiteral("Executable is unavailable"));
    }

    void unavailableExecutionDoesNotReachTheBackend()
    {
        FakePlatformBackend backend;
        ActionDispatcher dispatcher(&backend);
        const QJsonObject missingApplication{
            {QStringLiteral("type"), QStringLiteral("application")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("desktopId"), QStringLiteral("missing.desktop")}}}};

        QString error;
        QVERIFY(!dispatcher.execute(missingApplication, true, &error));
        QCOMPARE(error, QStringLiteral("Application is not installed"));
        QCOMPARE(backend.launchCalls, 0);

        error.clear();
        QVERIFY(!dispatcher.execute({{QStringLiteral("type"), QStringLiteral("none")}}, true, &error));
        QCOMPARE(error, QStringLiteral("Choose an action"));
        QCOMPARE(backend.launchCalls, 0);
        QCOMPARE(backend.systemActionCalls, 0);
    }

    void installedApplicationIsDispatchedWithFocusPreference()
    {
        FakePlatformBackend backend;
        backend.availableApplications.append({QStringLiteral("org.example.editor.desktop"),
                                              QStringLiteral("Editor"),
                                              {},
                                              {}});
        ActionDispatcher dispatcher(&backend);
        dispatcher.setApplications(backend.availableApplications);

        const QJsonObject action{
            {QStringLiteral("type"), QStringLiteral("application")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("desktopId"), QStringLiteral("org.example.editor.desktop")}}}};
        QString error;
        QVERIFY2(dispatcher.execute(action, false, &error), qPrintable(error));
        QCOMPARE(backend.launchCalls, 1);
        QCOMPARE(backend.launchedId, QStringLiteral("org.example.editor.desktop"));
        QVERIFY(!backend.lastFocusExisting);
        QVERIFY(error.isEmpty());
    }

    void failedBackendLaunchReturnsFailure()
    {
        FakePlatformBackend backend;
        backend.availableApplications.append({QStringLiteral("org.example.editor.desktop"),
                                              QStringLiteral("Editor"),
                                              {},
                                              {}});
        backend.launchResult = false;
        ActionDispatcher dispatcher(&backend);
        dispatcher.setApplications(backend.availableApplications);
        const QJsonObject action{
            {QStringLiteral("type"), QStringLiteral("application")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("desktopId"), QStringLiteral("org.example.editor.desktop")}}}};

        QString error;
        QVERIFY(!dispatcher.execute(action, true, &error));
        QCOMPARE(backend.launchCalls, 1);
        QCOMPARE(error, QStringLiteral("Platform rejected launch"));
    }

    // Media and desktop actions reach the backend under their prefixed ids,
    // system actions under their own.
    void systemMediaAndDesktopIdsReachTheBackend_data()
    {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("backendId");
        for (const char *id : {"lock", "suspend", "hibernate", "logout", "reboot", "poweroff", "screenshot"})
            QTest::addRow("system-%s", id) << QStringLiteral("system") << QString::fromLatin1(id) << QString::fromLatin1(id);
        for (const char *id : {"play-pause", "next", "previous", "stop", "volume-up", "volume-down", "mute"})
            QTest::addRow("media-%s", id) << QStringLiteral("media") << QString::fromLatin1(id)
                                          << QStringLiteral("media:") + QString::fromLatin1(id);
        for (const char *id : {"killactive", "centerwindow", "workspace-last", "movetoworkspace-next"})
            QTest::addRow("desktop-%s", id) << QStringLiteral("desktop") << QString::fromLatin1(id)
                                            << QStringLiteral("desktop:") + QString::fromLatin1(id);
    }
    void systemMediaAndDesktopIdsReachTheBackend()
    {
        QFETCH(QString, type);
        QFETCH(QString, id);
        QFETCH(QString, backendId);
        FakePlatformBackend backend;
        ActionDispatcher dispatcher(&backend);
        const QJsonObject action{{QStringLiteral("type"), type},
                                 {QStringLiteral("payload"), QJsonObject{{QStringLiteral("id"), id}}}};
        QString error;
        QVERIFY2(dispatcher.execute(action, true, &error), qPrintable(error));
        QCOMPARE(backend.systemActionCalls, 1);
        QCOMPARE(backend.lastSystemAction, backendId);
    }

    void desktopActionsAreUnavailableWhenBackendDoesNotSupportThem()
    {
        FakePlatformBackend backend;
        backend.desktopActionsSupported = false;
        ActionDispatcher dispatcher(&backend);
        const QJsonObject action{{QStringLiteral("type"), QStringLiteral("desktop")},
                                 {QStringLiteral("payload"), QJsonObject{{QStringLiteral("id"), QStringLiteral("fullscreen")}}}};
        QCOMPARE(dispatcher.unavailableReason(action),
                 QStringLiteral("Desktop actions are not supported on this platform"));
        QString error;
        QVERIFY(!dispatcher.execute(action, true, &error));
        QCOMPARE(backend.systemActionCalls, 0);
    }
};

QTEST_APPLESS_MAIN(ActionDispatcherTest)
#include "tst_ActionDispatcher.moc"
