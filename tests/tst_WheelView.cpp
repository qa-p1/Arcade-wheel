// The ring's motion and targeted-petal look (Arcade motion spec v2): the ring
// opens from its centre within about 150 ms, shows at once with reduced motion,
// and only the targeted petal carries the accent ring.
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QtTest>
#include <QtQml/qqmlextensionplugin.h>
#include <memory>

Q_IMPORT_QML_PLUGIN(ArcadePlugin)
Q_IMPORT_QML_PLUGIN(ArcadeWheelPlugin)

namespace {
const QByteArray Ring = R"(
import QtQuick
import Arcade
import ArcadeWheel
Item {
    width: 520; height: 520
    property alias wheel: view
    Binding { target: Theme; property: "appId"; value: "arcade.wheel" }
    WheelView {
        id: view
        anchors.centerIn: parent
        deck: ({ name: "Main", actions: [ {name: "Files", type: "app"}, {name: "Terminal", type: "app"},
                 {name: "Browser", type: "app"}, {name: "Music", type: "app"}, {name: "Notes", type: "app"},
                 {name: "Settings", type: "app"}, {name: "Lock", type: "app"}, {name: "Screenshot", type: "app"} ] })
        appearance: ({})
        opened: false
    }
}
)";

QQuickItem *child(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name) return root;
    for (auto *item : root->childItems())
        if (auto *found = child(item, name)) return found;
    return nullptr;
}
} // namespace

class WheelViewTest : public QObject {
    Q_OBJECT
    std::unique_ptr<QQuickView> m_view;
    QQuickItem *m_wheel = nullptr;

    void load(bool reduceMotion)
    {
        m_view = std::make_unique<QQuickView>();
        m_view->resize(520, 520);
        QQmlComponent component(m_view->engine());
        // A file URL, not qrc:/: from qrc:/ the engine finds the static Arcade module twice and calls it ambiguous.
        component.setData(Ring, QUrl::fromLocalFile(QDir::current().absoluteFilePath(QStringLiteral("tst_WheelView.qml"))));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(component.create());
        QVERIFY(root);
        root->setParent(m_view.get());
        root->setParentItem(m_view->contentItem());
        m_wheel = root->property("wheel").value<QQuickItem *>();
        QVERIFY(m_wheel);
        m_wheel->setProperty("reduceMotion", reduceMotion);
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

private slots:
    void cleanup()
    {
        m_wheel = nullptr;
        m_view.reset();
    }
    void opensFromTheCentreWithinTheSpec()
    {
        load(false);
        QElapsedTimer timer;
        timer.start();
        m_wheel->setProperty("opened", true);
        // Never scaled from far away: the first frame is already at 97 % or more.
        QCoreApplication::processEvents();
        for (int i = 0; i < 8; i++) QVERIFY(child(m_wheel, QStringLiteral("slot-%1").arg(i))->scale() >= 0.969);
        // No petal overshoots by more than 4 % while it settles.
        qreal largest = 0;
        while (!settled(8) && timer.elapsed() < 1000) {
            for (int i = 0; i < 8; i++) largest = qMax(largest, child(m_wheel, QStringLiteral("slot-%1").arg(i))->scale());
            QTest::qWait(4);
        }
        QVERIFY(settled(8));
        QVERIFY2(largest <= 1.04, qPrintable(QString::number(largest)));
        // 150 ms in the spec; CI machines get headroom, but the old cascade (0.5 s for eight petals) fails.
        QVERIFY2(timer.elapsed() < 450, qPrintable(QString::number(timer.elapsed())));
        QTRY_COMPARE_WITH_TIMEOUT(child(m_wheel, "hub")->opacity(), 1.0, 300);
    }
    void reducedMotionShowsTheRingAtOnce()
    {
        load(true);
        m_wheel->setProperty("opened", true);
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
    }
    void onlyTheTargetedPetalCarriesTheAccentRing()
    {
        load(true);
        m_wheel->setProperty("opened", true);
        m_wheel->setProperty("selectedIndex", 2);
        QTRY_VERIFY_WITH_TIMEOUT(settled(8), 200);
        for (int i = 0; i < 8; i++) {
            auto *ring = child(m_wheel, QStringLiteral("accentRing-%1").arg(i));
            QVERIFY(ring);
            QTRY_COMPARE_WITH_TIMEOUT(ring->isVisible(), i == 2, 200);
        }
        m_wheel->setProperty("selectedIndex", 4);
        QTRY_VERIFY_WITH_TIMEOUT(child(m_wheel, "accentRing-4")->isVisible(), 200);
        QTRY_VERIFY_WITH_TIMEOUT(!child(m_wheel, "accentRing-2")->isVisible(), 200);
    }
};

QTEST_MAIN(WheelViewTest)
#include "tst_WheelView.moc"
