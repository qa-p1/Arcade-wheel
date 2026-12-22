#include "core/WheelController.h"
#include <ArcadeSound.h>
#include <QGuiApplication>
#include <QFile>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQuickView>
#include <QQuickItem>
#include <QQmlContext>
#include <QWheelEvent>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(ArcadePlugin)
Q_IMPORT_QML_PLUGIN(ArcadeWheelPlugin)

class ControllerBackend final : public PlatformBackend {
public:
    QString name() const override { return "test"; }
    void configureTrigger(const QJsonObject &trigger) override
    {
        configured = trigger;
        ++configures;
    }
    QString shortcutConflict(const QString &shortcut) const override
    {
        return shortcut == "Volume Mute" ? QStringLiteral("Volume Mute is already used") : QString();
    }
    bool prepareOverlay(QQuickWindow *, QString *) override { return true; }
    QPointF cursorPosition() const override { return cursor; }
    bool movePointer(const QPointF &position) override
    {
        moves << position;
        return true;
    }
    QVector<DiscoveredApplication> applications() const override
    {
        return {{"test.desktop", "Test app", {}, {}}, {"second.desktop", "Second", {}, {}}, {"third.desktop", "Third", {}, {}}, {"fourth.desktop", "Fourth", {}, {}}, {"fifth.desktop", "Fifth", {}, {}}};
    }
    bool launchApplication(const QString &id, bool, QString *error) override
    {
        ++launches;
        launchedIds << id;
        if (fail && error) *error = "Intentional launch failure";
        return !fail;
    }
    bool performSystemAction(const QString &id, QString *) override
    {
        systemActions << id;
        // An action that moves the pointer on purpose.
        if (id == QStringLiteral("test:warp")) moves << QPointF(9, 9);
        return true;
    }
    bool setStartOnLogin(bool enabled, QString *error) override
    {
        if (loginFails) {
            if (error) *error = "Login entry refused";
            return false;
        }
        login = enabled;
        return true;
    }
    bool startOnLogin() const override { return login; }
    void setShortcutRecording(bool enabled) override { recording = enabled; }
    bool recording = false;
    QPointF cursor{5, 5};
    QList<QPointF> moves;
    int launches = 0;
    QStringList launchedIds;
    int configures = 0;
    QJsonObject configured;
    bool fail = false;
    bool login = false;
    bool loginFails = false;
    QStringList systemActions;
};
static QJsonObject readConfig(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}
class WheelControllerTest final : public QObject {
    Q_OBJECT
    static void addGroup(WheelController &controller, const QString &gesture, const QStringList &ids)
    {
        for (const auto &id : ids)
            controller.setCenterGestureAction(gesture, -1, {{"type", "application"}, {"name", id}, {"payload", QVariantMap{{"desktopId", id}}}});
    }
    static void centerClick(WheelController &controller)
    {
        QVERIFY(controller.centerPressed(controller.visualCenterX(), controller.visualCenterY()));
        controller.centerReleased(controller.visualCenterX(), controller.visualCenterY());
    }
private slots:
    // ---- Pointer (RD-WHEEL-3) -------------------------------------------------

    void theWheelWarpsThePointerToItsCentreOnOpen()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        backend.cursor = {400, 300};
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.showWheel();
        QTRY_VERIFY(!backend.moves.isEmpty());
        QVERIFY(backend.moves.first() != QPointF(400, 300));
    }
    void closingTheWheelPutsThePointerBack_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("cancel") << "cancel";
        QTest::newRow("release in the middle") << "release";
        QTest::newRow("hide command") << "hide";
    }
    void closingTheWheelPutsThePointerBack()
    {
        QFETCH(QString, how);
        QTemporaryDir dir;
        ControllerBackend backend;
        backend.cursor = {400, 300};
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        if (how == "release") controller.pressTrigger();
        else controller.showWheel();
        QTRY_VERIFY(!backend.moves.isEmpty());
        if (how == "release") controller.releaseTrigger();
        else controller.cancelTrigger();
        QVERIFY(!controller.overlayVisible());
        QCOMPARE(backend.moves.last(), QPointF(400, 300));
    }
    void anActionThatMovesThePointerIsNotUndone()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        backend.cursor = {400, 300};
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        const QString deck = controller.currentDeck().value("id").toString();
        QVERIFY(controller.setAction(deck, 0, {{"type", "system"}, {"name", "Warp"}, {"payload", QVariantMap{{"id", "test:warp"}}}}));
        QQuickView view;
        controller.setOverlayView(&view);
        controller.pressTrigger();
        QTRY_VERIFY(!backend.moves.isEmpty());
        controller.pointerMoved(controller.visualCenterX(), controller.visualCenterY() - 160);
        QCOMPARE(controller.selectedIndex(), 0);
        controller.releaseTrigger();
        QTRY_COMPARE(backend.systemActions, QStringList{"test:warp"});
        QCOMPARE(backend.moves.last(), QPointF(9, 9));
    }
    // ---- Undo for deck changes that take actions away -------------------------
    void cutPositionsClearedSlotsAndDeletedDecksComeBack()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        const QString deck = controller.currentDeck().value("id").toString();
        controller.resizeDeck(deck, 8);
        for (int i = 0; i < 8; ++i)
            QVERIFY(controller.setAction(deck, i, {{"type", "url"}, {"name", QString("Site %1").arg(i)}, {"payload", QVariantMap{{"url", "https://example.com/"}}}}));
        const auto names = [&] {
            QStringList out;
            for (const auto &action : controller.currentDeck().value("actions").toList()) out << action.toMap().value("name").toString();
            return out;
        };
        const QStringList all = names();
        QVERIFY(!controller.deckUndoAvailable());
        QVERIFY(!controller.undoDeckChange());
        QSignalSpy offers(&controller, &WheelController::deckChangeUndoable);

        controller.resizeDeck(deck, 5);
        QCOMPARE(names().size(), 5);
        QCOMPARE(offers.takeLast().first().toString(), QString("Removed 3 actions."));
        QVERIFY(controller.undoDeckChange());
        QCOMPARE(names(), all);
        QVERIFY(!controller.deckUndoAvailable());

        // Choosing the larger size again does the same.
        controller.resizeDeck(deck, 6);
        controller.resizeDeck(deck, 8);
        QCOMPARE(names(), all);

        QVERIFY(controller.setAction(deck, 2, {{"type", "none"}, {"name", ""}}));
        QCOMPARE(offers.takeLast().first().toString(), QString("Cleared “Site 2”."));
        QVERIFY(controller.undoDeckChange());
        QCOMPARE(names(), all);

        controller.createDeck();
        controller.selectDeck(0);
        const int decks = controller.deckCount();
        const QString name = controller.currentDeck().value("name").toString();
        controller.deleteDeck(deck);
        QCOMPARE(controller.deckCount(), decks - 1);
        QCOMPARE(offers.takeLast().first().toString(), QString("Deleted “%1”.").arg(name));
        QVERIFY(controller.undoDeckChange());
        QCOMPARE(controller.deckCount(), decks);
        QCOMPARE(controller.currentDeck().value("id").toString(), deck);
        QCOMPARE(names(), all);

        // A later edit is never thrown away by an older undo.
        controller.resizeDeck(deck, 7);
        QVERIFY(controller.deckUndoAvailable());
        controller.setDeckName(deck, "Renamed");
        QVERIFY(!controller.deckUndoAvailable());
        QVERIFY(!controller.undoDeckChange());
        QCOMPARE(controller.currentDeck().value("name").toString(), QString("Renamed"));

        // Cutting only empty positions loses nothing, so there is nothing to undo.
        controller.resizeDeck(deck, 8);
        offers.clear();
        controller.resizeDeck(deck, 7);
        QVERIFY(offers.isEmpty());
        QVERIFY(!controller.deckUndoAvailable());
    }
    // ---- Sounds (Link SPEC §8.8) --------------------------------------------

    void soundsFollowTheWheel()
    {
        struct Record : ArcadeLink::SoundOutput {
            QStringList *clips;
            explicit Record(QStringList *c) : clips(c) {}
            void play(const QString &clip, const QByteArray &, double) override { clips->append(clip); }
        };
        QTemporaryDir dir;
        QStringList clips;
        ArcadeLink::ArcadeSound player(QStringLiteral("arcade.wheel"), ArcadeLink::Locations::under(dir.filePath("link")),
                                       std::make_unique<Record>(&clips), -5000, [] { return ArcadeLink::OsSoundGates{}; });
        ControllerBackend backend;
        backend.cursor = {400, 300};
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        controller.setSoundPlayer(&player);
        const QString deck = controller.currentDeck().value("id").toString();
        QVERIFY(controller.setAction(deck, 0, {{"type", "system"}, {"name", "Warp"}, {"payload", QVariantMap{{"id", "test:warp"}}}}));
        QQuickView view;
        controller.setOverlayView(&view);
        controller.pressTrigger();
        QTRY_VERIFY(controller.overlayVisible());
        QTest::qWait(70);
        controller.pointerMoved(controller.visualCenterX() + 160, controller.visualCenterY());
        QVERIFY(controller.selectedIndex() > 0);
        QTest::qWait(70);
        controller.pointerMoved(controller.visualCenterX(), controller.visualCenterY() - 160);
        QCOMPARE(controller.selectedIndex(), 0);
        QTest::qWait(70);
        controller.releaseTrigger();
        QCOMPARE(clips, (QStringList{"open", "tick", "tick", "select"}));

        // Released in the middle: the wheel closes with no action.
        clips.clear();
        QTest::qWait(70);
        controller.pressTrigger();
        QTRY_VERIFY(controller.overlayVisible());
        QTest::qWait(70);
        controller.releaseTrigger();
        QCOMPARE(clips, (QStringList{"open", "close"}));
    }
    void aWheelThatNeverMovedThePointerRestoresNothing()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.cancelTrigger();
        QVERIFY(backend.moves.isEmpty());
    }

    // ---- Import through the controller (WH-4, WH-6) ---------------------------

    void aRefusedImportKeepsEveryDeck()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        controller.createDeck();
        QCOMPARE(controller.deckCount(), 2);
        const auto before = controller.config().value("decks");
        const QString bad = dir.filePath("bad.json");
        QFile file(bad);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"schemaVersion":4,"decks":"nope"})");
        file.close();
        const bool accepted = controller.importConfig(bad);
        QVERIFY(!accepted);
        QVERIFY(!controller.lastError().isEmpty());
        QCOMPARE(controller.config().value("decks"), before);
        QCOMPARE(controller.deckCount(), 2);
    }
    void aSuccessfulImportClearsTheLastError()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QVERIFY(!controller.importConfig(dir.filePath("missing.json")));
        QVERIFY(!controller.lastError().isEmpty());
        const QString good = dir.filePath("good.json");
        QVERIFY(controller.exportConfig(good));
        QVERIFY(controller.importConfig(good));
        QVERIFY2(controller.lastError().isEmpty(), qPrintable(controller.lastError()));
    }
    void nonObjectJsonIsNotReportedAsNoError()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        const QString path = dir.filePath("array.json");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[1,2,3]");
        file.close();
        QVERIFY(!controller.importConfig(path));
        QVERIFY2(!controller.lastError().contains("no error occurred"), qPrintable(controller.lastError()));
    }

    // ---- Escape (WH-1, WH-5) ---------------------------------------------------

    void escapeClosesSettingsAtTheTopView()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        settings.show();
        QVERIFY(QTest::qWaitForWindowActive(&settings));
        QTest::keyClick(&settings, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!settings.isVisible(), 500);
    }
    void escapeInAPopupClosesOnlyThePopup()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        settings.show();
        QVERIFY(QTest::qWaitForWindowActive(&settings));
        auto *dialog = settings.rootObject()->findChild<QObject *>("resetDialog");
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QTest::keyClick(&settings, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(settings.isVisible()); // the dialog took the key; Settings stays
        QTest::keyClick(&settings, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!settings.isVisible(), 500); // now at the top view
    }
    void escapeCancelsADestructiveDialog()
    {
        // WH-5: the kit's destructive dialogs ignored Escape (NoAutoClose).
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        controller.createDeck();
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        settings.show();
        QVERIFY(QTest::qWaitForWindowActive(&settings));
        auto *dialog = settings.rootObject()->findChild<QObject *>("resetDialog");
        QVERIFY(dialog);
        QVERIFY(dialog->property("destructive").toBool());
        const int decks = controller.deckCount();
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QTest::keyClick(&settings, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(controller.deckCount(), decks); // cancelled, nothing was reset
        QVERIFY(settings.isVisible());
    }

    void doubleClickLaunchesWholeGroupOnce()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        const QStringList ids{"test.desktop", "second.desktop", "third.desktop", "fourth.desktop", "fifth.desktop"};
        addGroup(controller, "doubleClick", ids);
        controller.pressTrigger();
        centerClick(controller);
        QVERIFY(controller.overlayVisible());
        QCOMPARE(backend.launches, 0);
        centerClick(controller);
        QVERIFY(!controller.overlayVisible());
        QTRY_COMPARE(backend.launchedIds, ids);
        controller.releaseTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 5);
    }
    void tripleClickDoesNotAlsoRunDoubleClick()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "doubleClick", {"test.desktop"});
        addGroup(controller, "tripleClick", {"second.desktop", "third.desktop"});
        controller.pressTrigger();
        centerClick(controller);
        centerClick(controller);
        QVERIFY(controller.overlayVisible());
        QCOMPARE(backend.launches, 0);
        centerClick(controller);
        QTRY_COMPARE(backend.launchedIds, QStringList({"second.desktop", "third.desktop"}));
        controller.releaseTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 2);
    }
    void releaseResolvesPendingDoubleAndSingleCancels()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "doubleClick", {"test.desktop"});
        addGroup(controller, "tripleClick", {"second.desktop"});
        controller.pressTrigger();
        centerClick(controller);
        centerClick(controller);
        controller.releaseTrigger();
        QTRY_COMPARE(backend.launches, 1);
        controller.pressTrigger();
        centerClick(controller);
        controller.releaseTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 1);
        QVERIFY(!controller.overlayVisible());
    }
    void singleClickRunsGroupAndPlainReleaseStillCloses()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "singleClick", {"test.desktop", "second.desktop"});
        controller.pressTrigger();
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
        QTest::qWait(10);
        QCOMPARE(backend.launches, 0);
        controller.pressTrigger();
        centerClick(controller);
        QVERIFY(!controller.overlayVisible());
        QTRY_COMPARE(backend.launchedIds, QStringList({"test.desktop", "second.desktop"}));
        controller.releaseTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 2);
        controller.setCenterGesture("singleClick", "Disabled", false);
        controller.pressTrigger();
        centerClick(controller);
        QVERIFY(!controller.overlayVisible());
        QTest::qWait(10);
        QCOMPARE(backend.launches, 2);
    }
    void pressAfterLostReleaseOpensAtOnce()
    {
        // A gesture runs while the trigger is held and the compositor drops
        // the release; the backend reports the next press as cancel+press.
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        emit backend.triggerPressed();
        centerClick(controller);
        QVERIFY(!controller.overlayVisible());
        emit backend.triggerCancelled();
        emit backend.triggerPressed();
        QVERIFY(controller.overlayVisible());
        emit backend.triggerPressed();
        emit backend.triggerCancelled();
        emit backend.triggerPressed();
        QVERIFY(controller.overlayVisible());
        emit backend.triggerReleased();
        QVERIFY(!controller.overlayVisible());
    }
    void singleClickWaitsForMultiClickGestures()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "singleClick", {"test.desktop"});
        addGroup(controller, "doubleClick", {"second.desktop"});
        controller.pressTrigger();
        centerClick(controller);
        QVERIFY(controller.overlayVisible());
        QCOMPARE(backend.launches, 0);
        QTRY_COMPARE(backend.launchedIds, QStringList({"test.desktop"}));
        QVERIFY(!controller.overlayVisible());
        controller.releaseTrigger();
        QCOMPARE(backend.launches, 1);
        controller.pressTrigger();
        centerClick(controller);
        centerClick(controller);
        QTRY_COMPARE(backend.launchedIds, QStringList({"test.desktop", "second.desktop"}));
        controller.releaseTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 2);
        controller.pressTrigger();
        centerClick(controller);
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
        QTRY_COMPARE(backend.launchedIds, QStringList({"test.desktop", "second.desktop", "test.desktop"}));
        QTest::qWait(300);
        QCOMPARE(backend.launches, 3);
    }
    void longPressAndLeavingCenter()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "longPress", {"test.desktop", "second.desktop", "third.desktop"});
        controller.updateSetting("centerGestures", "longPressMs", 250);
        controller.pressTrigger();
        QVERIFY(controller.centerPressed(controller.visualCenterX(), controller.visualCenterY()));
        QTRY_COMPARE(backend.launches, 3);
        controller.centerReleased(controller.visualCenterX(), controller.visualCenterY());
        controller.releaseTrigger();
        QCOMPARE(backend.launches, 3);
        controller.pressTrigger();
        QVERIFY(controller.centerPressed(controller.visualCenterX(), controller.visualCenterY()));
        controller.pointerMoved(controller.visualCenterX() + 100, controller.visualCenterY());
        QVERIFY(!controller.centerGesturePressed());
        QTest::qWait(300);
        QCOMPARE(backend.launches, 3);
        controller.cancelTrigger();
    }
    void cancelledPreviewAndDisabledGesturesNeverRun()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        addGroup(controller, "doubleClick", {"test.desktop"});
        addGroup(controller, "tripleClick", {"second.desktop"});
        controller.pressTrigger();
        centerClick(controller);
        centerClick(controller);
        controller.cancelTrigger();
        controller.pressTrigger();
        QTest::qWait(300);
        QCOMPARE(backend.launches, 0);
        controller.previewOverlay();
        centerClick(controller);
        centerClick(controller);
        centerClick(controller);
        QCOMPARE(backend.launches, 0);
        controller.cancelTrigger();
        controller.setCenterGesture("doubleClick", "Disabled", false);
        controller.setCenterGesture("tripleClick", "Disabled", false);
        controller.pressTrigger();
        centerClick(controller);
        QVERIFY(!controller.overlayVisible());
        QCOMPARE(backend.launches, 0);
    }
    void groupContinuesAfterMissingApplication()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        QSignalSpy errors(&controller, &WheelController::actionFailed);
        addGroup(controller, "doubleClick", {"missing.desktop", "test.desktop", "second.desktop"});
        controller.pressTrigger();
        centerClick(controller);
        centerClick(controller);
        QTRY_COMPARE(backend.launches, 2);
        QCOMPARE(errors.size(), 1);
        QVERIFY(!controller.overlayVisible());
    }
    void nativeDoubleClickReachesCenterRecognizer()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        addGroup(controller, "doubleClick", {"test.desktop", "second.desktop"});
        QQuickView overlay;
        overlay.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        overlay.loadFromModule("ArcadeWheel", "Overlay");
        QCOMPARE(overlay.status(), QQuickView::Ready);
        overlay.setResizeMode(QQuickView::SizeRootObjectToView);
        controller.setOverlayView(&overlay);
        controller.pressTrigger();
        QTest::qWait(50);
        const QPointF center(overlay.width() / 2.0, overlay.height() / 2.0);
        QTest::mouseDClick(&overlay, Qt::LeftButton, Qt::NoModifier, center.toPoint(), 20);
        QTRY_COMPARE(backend.launches, 2);
        controller.releaseTrigger();
        QCOMPARE(backend.launches, 2);
    }
    void centerEditorPersistsActionsAndKeepsTrigger()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        {
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            QVERIFY(controller.applyShortcut("Tab", false));
            const int registrations = backend.configures;
            addGroup(controller, "doubleClick", {"test.desktop", "second.desktop", "third.desktop"});
            controller.setCenterGesture("doubleClick", "My workspace", true);
            controller.moveCenterGestureAction("doubleClick", 2, 0);
            controller.removeCenterGestureAction("doubleClick", 2);
            QCOMPARE(backend.configures, registrations);
            QQuickView settings;
            settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
            settings.loadFromModule("ArcadeWheel", "SettingsWindow");
            QCOMPARE(settings.status(), QQuickView::Ready);
            QVERIFY(QMetaObject::invokeMethod(settings.rootObject(), "showPage", Q_ARG(QVariant, 4)));
            QTRY_VERIFY(settings.rootObject()->findChild<QObject *>("centerGesturesPage"));
        }
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, path);
        controller.initialize();
        QCOMPARE(backend.configured.value("shortcut").toString(), QString("Tab"));
        const auto group = controller.config().value("centerGestures").toMap().value("doubleClick").toMap();
        QCOMPARE(group.value("name").toString(), QString("My workspace"));
        QVERIFY(group.value("enabled").toBool());
        QCOMPARE(group.value("actions").toList().size(), 2);
        QCOMPARE(group.value("actions").toList().first().toMap().value("payload").toMap().value("desktopId").toString(), QString("third.desktop"));
    }
    void mutePulseReportsUnsupportedHoldWithoutChangingInteraction()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        QVERIFY(controller.applyShortcut("Volume Mute", true));
        controller.pressTrigger();
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
        QVERIFY(controller.triggerStatus().contains("immediate release"));
        QCOMPARE(backend.launches, 0);
        controller.pressTrigger();
        QTest::qWait(60);
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
    }
    void wheelEventSwitchesDeckWhileModifierHeld()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        controller.createDeck();
        controller.selectDeck(0);
        QQuickView overlay;
        overlay.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        overlay.loadFromModule("ArcadeWheel", "Overlay");
        QCOMPARE(overlay.status(), QQuickView::Ready);
        overlay.setResizeMode(QQuickView::SizeRootObjectToView);
        controller.setOverlayView(&overlay);
        controller.pressTrigger();
        QTest::qWait(50);
        const QPointF center(overlay.width() / 2.0, overlay.height() / 2.0);
        QWheelEvent wheel(center, center, {}, QPoint(0, -120), Qt::NoButton, Qt::AltModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&overlay, &wheel);
        QCOMPARE(controller.currentDeckIndex(), 1);
        controller.cancelTrigger();
    }
    void settingsFocusDoesNotCaptureShortcutOrCancelWheel()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView overlay;
        controller.setOverlayView(&overlay);
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        QVERIFY(QMetaObject::invokeMethod(settings.rootObject(), "showPage", Q_ARG(QVariant, 1)));
        settings.show();
        QQuickItem *field = nullptr;
        QTRY_VERIFY((field = settings.rootObject()->findChild<QQuickItem *>("shortcutRecorder")));
        field->forceActiveFocus();
        QCoreApplication::processEvents();
        QVERIFY(!backend.recording);
        QVERIFY(field->setProperty("recording", true));
        QVERIFY(backend.recording);
        QVERIFY(field->setProperty("recording", false));
        settings.rootObject()->forceActiveFocus();
        controller.pressTrigger();
        field->forceActiveFocus();
        QCoreApplication::processEvents();
        QVERIFY(!backend.recording);
        QVERIFY(controller.overlayVisible());
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
    }
    void incomingPickerRequiresAChosenSlotAndOneConfirmation()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        const QVariantMap draft{{"type", "command"}, {"name", "printf"}, {"payload", QVariantMap{{"command", "/usr/bin/printf literal"}}}};
        QVERIFY(controller.beginLinkAction(draft, "Arcade Lens"));
        const auto before = controller.config();
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        settings.show();
        auto *picker = settings.rootObject()->findChild<QObject *>("actionPicker");
        QVERIFY(picker);
        QTRY_VERIFY(picker->property("visible").toBool());
        QVERIFY(picker->property("linkMode").toBool());
        QCOMPARE(picker->property("slotIndex").toInt(), -1);
        auto *save = picker->findChild<QObject *>("saveActionButton");
        auto *slot = picker->findChild<QObject *>("placementSlot");
        QVERIFY(save);
        QVERIFY(slot);
        QVERIFY(!save->property("enabled").toBool());
        QCOMPARE(controller.config(), before);
        QVERIFY(QMetaObject::invokeMethod(slot, "activated", Q_ARG(int, 0)));
        QTRY_VERIFY(save->property("enabled").toBool());
        QCOMPARE(controller.config(), before);
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QVERIFY(!controller.linkPending());
        QCOMPARE(controller.currentDeck().value("actions").toList().first().toMap().value("payload").toMap().value("command").toString(),
                 QStringLiteral("/usr/bin/printf literal"));
    }
    void pickerSavesTheChosenListAction_data()
    {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QString>("combo");
        QTest::addColumn<int>("index");
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("name");
        QTest::addRow("system") << "system" << "systemCombo" << 4 << "reboot" << "Restart";
        QTest::addRow("media") << "media" << "mediaCombo" << 6 << "mute" << "Mute / unmute";
        QTest::addRow("desktop") << "desktop" << "desktopCombo" << 4 << "killactive" << "Close window";
    }
    void pickerSavesTheChosenListAction()
    {
        QFETCH(QString, type);
        QFETCH(QString, combo);
        QFETCH(int, index);
        QFETCH(QString, id);
        QFETCH(QString, name);
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView settings;
        settings.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
        settings.loadFromModule("ArcadeWheel", "SettingsWindow");
        QCOMPARE(settings.status(), QQuickView::Ready);
        settings.show();
        auto *picker = settings.rootObject()->findChild<QObject *>("actionPicker");
        QVERIFY(picker);
        const QVariantMap deck = controller.currentDeck();
        const QVariant emptySlot = QVariantMap{{"type", "none"}};
        QVERIFY(QMetaObject::invokeMethod(picker, "editAction", Q_ARG(QVariant, deck.value("id")), Q_ARG(QVariant, 0),
                                          Q_ARG(QVariant, emptySlot)));
        picker->setProperty("selectedType", type);
        auto *box = picker->findChild<QObject *>(combo);
        QVERIFY(box);
        QVERIFY(box->setProperty("currentIndex", index));
        QVERIFY(QMetaObject::invokeMethod(picker, "saveAction"));
        const auto saved = controller.currentDeck().value("actions").toList().first().toMap();
        QCOMPARE(saved.value("type").toString(), type);
        QCOMPARE(saved.value("payload").toMap().value("id").toString(), id);
        QCOMPARE(saved.value("name").toString(), name);
    }
    void shortcutAndOverrideSurviveRestart()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("config.json");
        {
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            QVERIFY(!controller.applyShortcut("Volume Mute", false));
            QVERIFY(controller.applyShortcut("Volume Mute", true));
            QCOMPARE(backend.configured.value("overrideConflict").toBool(), true);
            const int count = backend.configures;
            controller.updateSetting("trigger", "holdThresholdMs", 120);
            QCOMPARE(backend.configures, count);
        }
        {
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            QCOMPARE(backend.configured.value("shortcut").toString(), QString("Volume Mute"));
            QVERIFY(backend.configured.value("overrideConflict").toBool());
            QCOMPARE(backend.configured.value("holdThresholdMs").toInt(), 120);
            // No system shortcut on any desktop (macOS keeps Ctrl+Down, read as Command+Down, for itself).
            QVERIFY(controller.applyShortcut("Ctrl+Alt+K", false));
        }
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, path);
        controller.initialize();
        QCOMPARE(backend.configured.value("shortcut").toString(), QString("Ctrl+Alt+K"));
        QVERIFY(!backend.configured.value("overrideConflict").toBool());
    }
    void registryShortcutWarningKeepsTheSavedShortcutUntilConfirmed()
    {
        QTemporaryDir dir;
        const auto previous = qgetenv("ARCADE_HOME");
        qputenv("ARCADE_HOME", dir.filePath("arcade").toUtf8());
        {
            const QJsonObject manifest{{"schema", 1}, {"id", ArcadeLink::Ids::Box}, {"name", "Arcade Box"}, {"version", "1"}, {"executable", QCoreApplication::applicationFilePath()}, {"link", QJsonObject{{"protocol", QJsonArray{1}}}}, {"settings", QJsonObject{{"linkEnabled", true}}}, {"actions", QJsonArray{}}, {"shortcuts", QJsonArray{QJsonObject{{"id", "island"}, {"accelerator", "Alt+Control+Space"}}}}};
            QVERIFY(ArcadeLink::writeManifest(ArcadeLink::Locations::discover(), manifest));
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, dir.filePath("config.json"));
            controller.initialize();
            QTRY_VERIFY_WITH_TIMEOUT(controller.connectedApps().first().toMap().value("installed").toBool(), 5000);
            QCOMPARE(controller.peerDisplayName(ArcadeLink::Ids::Box), QStringLiteral("Arcade Box"));
            QCOMPARE(controller.peerDisplayName("unknown.caller"), QStringLiteral("unknown.caller"));
            const int registrations = backend.configures;
            QVERIFY(!controller.applyShortcut("Ctrl+Alt+Space", false));
#ifdef Q_OS_MACOS
            QCOMPARE(controller.shortcutConflict(), QStringLiteral("Arcade Box already uses \u2303\u2325Space."));
#else
            QCOMPARE(controller.shortcutConflict(), QStringLiteral("Arcade Box already uses Ctrl+Alt+Space."));
#endif
            QVERIFY(controller.shortcutPeerConflict());
            // Link 1.4 (SPEC 8.5): a peer's chord can be taken from it.
            QVERIFY(controller.shortcutCanOverwrite());
            QCOMPARE(controller.shortcutOverwriteLabel(), QStringLiteral("Take it from Box"));
            QCOMPARE(backend.configures, registrations);
            QCOMPARE(controller.config().value("trigger").toMap().value("shortcut").toString(), QStringLiteral("F8"));
            QVERIFY(controller.applyShortcut("Ctrl+Alt+Space", true));
            QCOMPARE(controller.config().value("trigger").toMap().value("shortcut").toString(), QStringLiteral("Ctrl+Alt+Space"));
            // An empty app.shortcuts.set (another app took it): no trigger, and "none" is kept.
            const int beforeClear = backend.configures;
            QVERIFY(controller.clearShortcut());
            QVERIFY(controller.config().value("trigger").toMap().value("shortcut").toString().isEmpty());
            QVERIFY(backend.configures > beforeClear);
        }
        qputenv("ARCADE_HOME", previous);
    }
    void centeredSelectionLaunchesBeforeExitFinishes()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.pressTrigger();
        QCOMPARE(controller.visualCenterX(), view.width() / 2.0);
        QCOMPARE(controller.visualCenterY(), view.height() / 2.0);
        QCOMPARE(controller.selectedIndex(), -1);
        controller.pointerMoved(controller.visualCenterX(), controller.visualCenterY() - 160);
        QCOMPARE(controller.selectedIndex(), 0);
        controller.releaseTrigger();
        QVERIFY(!controller.overlayVisible());
        QVERIFY(view.isVisible()); // Native surface remains for the short exit.
        QTRY_COMPARE(backend.launches, 1);
        controller.finishClose();
        QVERIFY(!view.isVisible());
        controller.releaseTrigger();
        QCOMPARE(backend.launches, 1);
    }
    void centerAndPreviewNeverExecute()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.pressTrigger();
        controller.releaseTrigger();
        controller.previewOverlay();
        controller.pointerMoved(controller.visualCenterX(), controller.visualCenterY() - 160);
        controller.activateSlot(0);
        QCOMPARE(backend.launches, 0);
        controller.releaseTrigger();
        QTest::qWait(10);
        QCOMPARE(backend.launches, 0);
        QVERIFY(!controller.overlayVisible());
    }
    void clickLaunchAndRapidReopen()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.showWheel();
        controller.activateSlot(0);
        controller.pressTrigger();
        controller.finishClose();
        QVERIFY(controller.overlayVisible());
        QVERIFY(view.isVisible());
        QTRY_COMPARE(backend.launches, 1);
        controller.cancelTrigger();
        controller.finishClose();
        QVERIFY(!view.isVisible());
    }
    void shortHoldAndBackendDisconnectCancel()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        controller.updateSetting("trigger", "holdThresholdMs", 100);
        controller.pressTrigger();
        controller.releaseTrigger();
        QTest::qWait(130);
        QVERIFY(!controller.overlayVisible());
        QCOMPARE(backend.launches, 0);
        controller.showWheel();
        controller.pointerMoved(controller.visualCenterX(), controller.visualCenterY() - 160);
        emit backend.triggerCancelled();
        QTest::qWait(10);
        QCOMPARE(backend.launches, 0);
    }
    void liveSettingsAreCoalescedAndFlushed()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        {
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            for (int radius = 150; radius <= 200; radius += 2) controller.updateSetting("appearance", "radius", radius);
            // Applied at once for the live preview, written once after the drag settles.
            QCOMPARE(controller.config().value("appearance").toMap().value("radius").toInt(), 200);
            QCOMPARE(readConfig(path).value("appearance").toObject().value("radius").toInt(), 148);
            QTRY_COMPARE(readConfig(path).value("appearance").toObject().value("radius").toInt(), 200);
            controller.updateSetting("appearance", "radius", 210); // Pending when the controller is destroyed.
        }
        QCOMPARE(readConfig(path).value("appearance").toObject().value("radius").toInt(), 210);
    }
    void startOnLoginFollowsTheOperatingSystem()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("config.json");
        const QString exported = dir.filePath("export.json");
        {
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            controller.updateSetting("general", "startOnLogin", true);
            QVERIFY(backend.login);
            QVERIFY(controller.exportConfig(exported));
            controller.resetDefaults(); // Reset turns the login entry off as well as the flag.
            QVERIFY(!backend.login);
            QVERIFY(controller.importConfig(exported)); // Import turns it back on.
            QVERIFY(backend.login);
            QVERIFY(readConfig(path).value("general").toObject().value("startOnLogin").toBool());
            QVERIFY(!QDir(dir.path()).entryList({QStringLiteral("config.json.backup-*.json")}, QDir::Files).isEmpty());
        }
        {
            // The entry was removed outside the app: show the real state.
            ControllerBackend backend;
            WheelController controller(&backend, nullptr, path);
            controller.initialize();
            QVERIFY(!controller.config().value("general").toMap().value("startOnLogin").toBool());
            backend.loginFails = true; // A refused import keeps the flag truthful.
            QVERIFY(controller.importConfig(exported));
            QVERIFY(!controller.config().value("general").toMap().value("startOnLogin").toBool());
            QVERIFY(!readConfig(path).value("general").toObject().value("startOnLogin").toBool());
            QVERIFY(controller.lastError().contains("refused"));
        }
    }
    void screenshotWaitsForTheWheelToLeaveTheScreen()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        const QString deck = controller.currentDeck().value("id").toString();
        controller.setAction(deck, 0, {{"type", "system"}, {"name", "Screenshot"}, {"payload", QVariantMap{{"id", "screenshot"}}}});
        controller.setAction(deck, 1, {{"type", "system"}, {"name", "Lock"}, {"payload", QVariantMap{{"id", "lock"}}}});
        controller.showWheel();
        controller.activateSlot(1);
        QTRY_COMPARE(backend.systemActions, QStringList({"lock"})); // Other actions stay immediate.
        controller.showWheel();
        controller.activateSlot(0);
        QTest::qWait(150);
        QCOMPARE(backend.systemActions.size(), 1);
        QTRY_COMPARE(backend.systemActions, QStringList({"lock", "screenshot"}));
    }
    void failureClosesAndReports()
    {
        QTemporaryDir dir;
        ControllerBackend backend;
        backend.fail = true;
        WheelController controller(&backend, nullptr, dir.filePath("config.json"));
        controller.initialize();
        QQuickView view;
        controller.setOverlayView(&view);
        QSignalSpy failures(&controller, &WheelController::actionFailed);
        controller.showWheel();
        controller.activateSlot(0);
        QTRY_COMPARE(failures.size(), 1);
        QVERIFY(!controller.overlayVisible());
        QVERIFY(controller.lastError().contains("Intentional"));
        QTRY_VERIFY_WITH_TIMEOUT(!view.isVisible(), 500);
    }
};
QTEST_MAIN(WheelControllerTest)
#include "tst_WheelController.moc"
