// The ring's motion and targeted-petal look (Arcade motion spec v2): the ring
// opens from its centre within about 150 ms, shows at once with reduced motion,
// and only the targeted petal carries the accent ring.
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QtTest>
#include <QtQml/qqmlextensionplugin.h>
#include <functional>
#include <memory>

Q_IMPORT_QML_PLUGIN(ArcadePlugin)
Q_IMPORT_QML_PLUGIN(ArcadeWheelPlugin)

namespace {
QVariantMap ring()
{
    QVariantList actions;
    for (const char *name : {"Files", "Terminal", "Browser", "Music", "Notes", "Settings", "Lock", "Screenshot"})
        actions << QVariantMap{{QStringLiteral("name"), QString::fromLatin1(name)}, {QStringLiteral("type"), QStringLiteral("app")}};
    return {{QStringLiteral("name"), QStringLiteral("Main")}, {QStringLiteral("actions"), actions}};
}

QQuickItem *child(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (auto *item : root->childItems())
        if (auto *found = child(item, name)) return found;
    return nullptr;
}
} // namespace

// load() reports its own failure; stop the test there so nothing touches a null ring.
#define LOAD_WHEEL(...)                         \
    do {                                        \
        load(__VA_ARGS__);                      \
        if (QTest::currentTestFailed()) return; \
        QVERIFY(m_wheel);                       \
    } while (false)

class WheelViewTest : public QObject {
    Q_OBJECT
    std::unique_ptr<QQuickView> m_view;
    QQuickItem *m_wheel = nullptr;

    // Loads the compiled WheelView from its module, the way the overlay and the
    // Settings tests do: inline QML that imports the static Arcade module from
    // qrc finds it twice and fails as ambiguous. Leaves m_wheel null on failure,
    // so callers QVERIFY it and a load error can never crash the test.
    void load(bool reduceMotion, const QString &mode = QStringLiteral("light"))
    {
        m_view = std::make_unique<QQuickView>();
        m_view->setColor(mode == QLatin1String("dark") ? QColor(0x2b, 0x33, 0x40) : QColor(0xc9, 0xd3, 0xde));
        m_view->setInitialProperties({{QStringLiteral("deck"), ring()},
                                      {QStringLiteral("appearance"), QVariantMap{}},
                                      {QStringLiteral("reduceMotion"), reduceMotion},
                                      {QStringLiteral("opened"), false}});
        m_view->setResizeMode(QQuickView::SizeViewToRootObject);
        m_view->loadFromModule("ArcadeWheel", "WheelView");
        QStringList errors;
        for (const auto &error : m_view->errors()) errors << error.toString();
        QVERIFY2(m_view->status() == QQuickView::Ready, qPrintable(errors.join(QLatin1Char('\n'))));
        // The kit theme is one singleton per engine, as in the overlay: Wheel's accent and the requested mode.
        auto *theme = m_view->engine()->singletonInstance<QObject *>("Arcade", "Theme");
        QVERIFY(theme);
        theme->setProperty("appId", QStringLiteral("arcade.wheel"));
        theme->setProperty("mode", mode);
        QVERIFY(m_view->rootObject());
        m_wheel = m_view->rootObject();
        m_view->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_view.get()));
    }
    bool settled(int count)
    {
        for (int i = 0; i < count; i++) {
            auto *slot = child(m_wheel, QStringLiteral("slot-%1").arg(i));
            if (!slot || slot->opacity() < 0.999 || qAbs(slot->property("progress").toReal() - 1.0) > 0.001) return false;
        }
        return true;
    }

    QQuickItem *slot(int index) { return child(m_wheel, QStringLiteral("slot-%1").arg(index)); }

private slots:
    void cleanup()
    {
        m_wheel = nullptr;
        m_view.reset();
    }
    void opensFromTheCentreWithinTheSpec()
    {
        LOAD_WHEEL(false);
        for (int i = 0; i < 8; i++) QVERIFY2(slot(i), qPrintable(QStringLiteral("slot-%1 missing").arg(i)));
        QVERIFY(child(m_wheel, QStringLiteral("hub")));
        QElapsedTimer timer;
        timer.start();
        m_wheel->setProperty("opened", true);
        // Never scaled from far away: the first frame is already at 97 % or more.
        QCoreApplication::processEvents();
        for (int i = 0; i < 8; i++) QVERIFY(slot(i)->scale() >= 0.969);
        // No petal overshoots by more than 4 % while it settles.
        qreal largest = 0;
        while (!settled(8) && timer.elapsed() < 1000) {
            for (int i = 0; i < 8; i++) largest = qMax(largest, slot(i)->scale());
            QTest::qWait(4);
        }
        QVERIFY(settled(8));
        QVERIFY2(largest <= 1.04, qPrintable(QString::number(largest)));
        // 150 ms in the spec; CI machines get headroom, but the old cascade (0.5 s for eight petals) fails.
        QVERIFY2(timer.elapsed() < 450, qPrintable(QString::number(timer.elapsed())));
        QTRY_COMPARE_WITH_TIMEOUT(child(m_wheel, QStringLiteral("hub"))->opacity(), 1.0, 300);
    }
    void reducedMotionShowsTheRingAtOnce()
    {
        LOAD_WHEEL(true);
        m_wheel->setProperty("opened", true);
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
    }
    void onlyTheTargetedPetalCarriesTheAccentRing()
    {
        LOAD_WHEEL(true);
        m_wheel->setProperty("opened", true);
        m_wheel->setProperty("selectedIndex", 2);
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
        for (int i = 0; i < 8; i++) {
            auto *ring = child(m_wheel, QStringLiteral("accentRing-%1").arg(i));
            QVERIFY(ring);
            QTRY_COMPARE_WITH_TIMEOUT(ring->isVisible(), i == 2, 200);
        }
        m_wheel->setProperty("selectedIndex", 4);
        QVERIFY(child(m_wheel, QStringLiteral("accentRing-4")));
        QVERIFY(child(m_wheel, QStringLiteral("accentRing-2")));
        QTRY_VERIFY_WITH_TIMEOUT(child(m_wheel, QStringLiteral("accentRing-4"))->isVisible(), 200);
        QTRY_VERIFY_WITH_TIMEOUT(!child(m_wheel, QStringLiteral("accentRing-2"))->isVisible(), 200);
    }
    // Every line of text on the overlay is 14 px or more (premium plan), with labels on.
    void overlayTextIsFourteenPixelsOrMore()
    {
        LOAD_WHEEL(true);
        m_wheel->setProperty("appearance", QVariantMap{{QStringLiteral("labels"), true}});
        m_wheel->setProperty("opened", true);
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
        int texts = 0;
        std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
            if (QByteArray(item->metaObject()->className()).startsWith("QQuickText")) {
                const QFont font = item->property("font").value<QFont>();
                ++texts;
                QVERIFY2(font.pixelSize() >= 14 || font.pointSizeF() * 96.0 / 72.0 >= 14,
                         qPrintable(item->property("text").toString() + QStringLiteral(": ") + QString::number(font.pixelSize())));
            }
            for (auto *childItem : item->childItems()) visit(childItem);
        };
        visit(m_wheel);
        QVERIFY(texts > 0);
    }
    // Petals sit on the kit's panel surface and the hub on its sunken surface in
    // both themes (no light glossy style), with Wheel's accent. Set
    // ARCADE_WHEEL_SHOTS to a directory to save each theme's ring as a PNG.
    void petalsUseTheKitSurfacesInLightAndDark_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QColor>("panel");
        QTest::addColumn<QColor>("accent");
        QTest::newRow("light") << QStringLiteral("light") << QColor(QStringLiteral("#ffffff")) << QColor(QStringLiteral("#9e6506"));
        QTest::newRow("dark") << QStringLiteral("dark") << QColor(QStringLiteral("#16181d")) << QColor(QStringLiteral("#f59e0b"));
    }
    void petalsUseTheKitSurfacesInLightAndDark()
    {
        QFETCH(QString, mode);
        QFETCH(QColor, panel);
        QFETCH(QColor, accent);
        LOAD_WHEEL(true, mode);
        m_wheel->setProperty("opened", true);
        m_wheel->setProperty("selectedIndex", 1);
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
        QCOMPARE(m_wheel->property("panelColor").value<QColor>(), panel);
        QCOMPARE(m_wheel->property("accentColor").value<QColor>(), accent);
        const QString shots = qEnvironmentVariable("ARCADE_WHEEL_SHOTS");
        if (!shots.isEmpty()) {
            QTest::qWait(150);
            QDir().mkpath(shots);
            QVERIFY(m_view->grabWindow().save(QDir(shots).filePath(QStringLiteral("wheel-%1.png").arg(mode))));
        }
    }
};

QTEST_MAIN(WheelViewTest)
#include "tst_WheelView.moc"
