#include "link/AppMetadata.h"
#include "core/WheelController.h"
#include "core/WheelPaths.h"

#include "core/IconTheme.h"
#include "core/WheelLogic.h"
#include "core/FirstFrame.h"
#include "core/AppSuggestions.h"
#include "link/WheelInvoke.h"

#include <ArcadeInstall.h>
#include <ArcadePaths.h>

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QEventLoop>
#include <QGuiApplication>
#include <QJsonArray>
#include <thread>
#include <QPointer>
#include <QJsonValue>
#include <QKeySequence>
#include <QQuickView>
#include <QScreen>
#include <QScopedValueRollback>
#include <QThread>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
template <typename F>
auto configWorker(F work)
{
    using Result = decltype(work());
    Result result{};
    QEventLoop loop;
    auto *worker = QThread::create([&] { result = work(); });
    QObject::connect(worker, &QThread::finished, &loop, &QEventLoop::quit);
    worker->start();
    loop.exec(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
    worker->wait();
    delete worker;
    return result;
}
// Matches hideOverlay()'s close fallback plus a compositor frame to unmap the
// surface, so a screenshot taken from the wheel does not capture the wheel.
constexpr int kScreenCaptureDelayMs = 320;
// Live settings (slider drags) are applied at once but written to disk only
// after this quiet period; every save is an atomic replace with fdatasync.
constexpr int kCoalescedSaveDelayMs = 250;

bool capturesScreen(const QJsonArray &actions)
{
    return std::any_of(actions.begin(), actions.end(), [](const QJsonValue &value) {
        const auto action = value.toObject();
        const QString type = action.value(QStringLiteral("type")).toString();
        const QJsonObject payload = action.value(QStringLiteral("payload")).toObject();
        const bool screenshot = type == QStringLiteral("system") && payload.value(QStringLiteral("id")).toString() == QStringLiteral("screenshot");
        const bool lensCapture = type == QStringLiteral("arcade") && (payload.value(QStringLiteral("input")).toString() == QStringLiteral("lens-selection") || payload.value(QStringLiteral("action")).toString().startsWith(QStringLiteral("lens.capture")));
        return screenshot || lensCapture;
    });
}
} // namespace

WheelController::WheelController(PlatformBackend *backend, QObject *parent, QString configPath)
    : QObject(parent), m_backend(backend), m_store(std::move(configPath)), m_dispatcher(backend)
{
    auto &arcade = m_dispatcher.arcade();
    connect(&m_hotkeyRecorder, &ArcadeLink::Hotkeys::Recorder::heldChanged, this, &WheelController::hotkeyHeldChanged);
    connect(&m_hotkeyRecorder, &ArcadeLink::Hotkeys::Recorder::chordRecorded, this, &WheelController::hotkeyRecorded);
    connect(&m_hotkeyRecorder, &ArcadeLink::Hotkeys::Recorder::invalidChord, this, &WheelController::hotkeyInvalid);
    connect(&m_hotkeyRecorder, &ArcadeLink::Hotkeys::Recorder::cancelled, this, &WheelController::hotkeyCancelled);
    connect(&m_hotkeyRecorder, &ArcadeLink::Hotkeys::Recorder::cleared, this, &WheelController::hotkeyCleared);
    connect(&arcade, &ArcadeLinkProvider::openFailed, this, [this](const QString &error) { reportError(error); emit actionFailed(error); });
    connect(&arcade, &ArcadeLinkProvider::changed, this, [this] {
        emit providersChanged();
        emit currentDeckChanged();
    });
    connect(&arcade, &ArcadeLinkProvider::jobStarted, this,
            [this](const QString &job, const QString &app, const QString &title, const QString &preview, bool outbound) {
                m_linkJobs.append(QVariantMap{{"id", job}, {"app", app}, {"title", title}, {"preview", preview}, {"outbound", outbound}, {"running", true}, {"fraction", -1.0}, {"message", "Working…"}});
                emit linkJobsChanged();
                emit linkActivityRequested();
            });
    connect(&arcade, &ArcadeLinkProvider::jobProgress, this, [this](const QString &job, double fraction, const QString &message) {
        for (auto &value : m_linkJobs) {
            auto row = value.toMap();
            if (row.value("id").toString() != job) continue;
            row.insert("fraction", fraction);
            row.insert("message", message);
            value = row;
        }
        emit linkJobsChanged();
    });
    connect(&arcade, &ArcadeLinkProvider::jobFinished, this, [this](const QString &job, const QJsonObject &result, const QString &error) {
        for (auto &value : m_linkJobs) {
            auto row = value.toMap();
            if (row.value("id").toString() != job) continue;
            row.insert("running", false);
            row.insert("fraction", error.isEmpty() ? 1.0 : -1.0);
            row.insert("message", error.isEmpty() ? result.value("message").toString("Done.") : error);
            row.insert("outputs", result.value("outputs").toArray().toVariantList());
            value = row;
        }
        emit linkJobsChanged();
        if (!error.isEmpty() && error != "Cancelled.") {
            reportError(error);
            emit actionFailed(error);
        }
    });
    m_holdTimer.setSingleShot(true);
    m_closeTimer.setSingleShot(true);
    m_centerClickTimer.setSingleShot(true);
    m_centerHoldTimer.setSingleShot(true);
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kCoalescedSaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &WheelController::flushPendingSave);
    connect(&m_centerClickTimer, &QTimer::timeout, this, &WheelController::finishCenterClicks);
    connect(&m_centerHoldTimer, &QTimer::timeout, this, [this] {
        if (m_visible && m_centerPressed) executeCenterGesture(QStringLiteral("longPress"));
    });
    connect(&m_closeTimer, &QTimer::timeout, this, &WheelController::finishClose);
    connect(backend, &PlatformBackend::triggerCancelled, this, &WheelController::cancelTrigger);
    connect(backend, &PlatformBackend::actionFailed, this, [this](const QString &error) {
        reportError(error);
        emit actionFailed(error);
    });
    connect(&m_holdTimer, &QTimer::timeout, this, &WheelController::openOverlay);
    connect(backend, &PlatformBackend::triggerPressed, this, &WheelController::pressTrigger);
    connect(backend, &PlatformBackend::triggerReleased, this, &WheelController::releaseTrigger);
    connect(backend, &PlatformBackend::triggerStatusChanged, this, [this](const QString &message) {
        if (m_triggerStatus == message) return;
        m_triggerStatus = message;
        emit triggerStatusChanged();
    });
}

WheelController::~WheelController()
{
    flushPendingSave();
}

bool WheelController::flushPendingSave()
{
    if (!m_savePending) return true;
    if (m_persisting) return false;
    m_saveTimer.stop();
    m_savePending = false;
    QString error;
    const QScopedValueRollback<bool> saving(m_persisting, true);
    if (configWorker([&] { return m_store.save(m_config, &error); })) return true;
    reportError(error);
    return false;
}

void WheelController::cancelBackgroundWork()
{
    m_dispatcher.arcade().cancelBackgroundWork();
}

void WheelController::initialize()
{
    refreshApplications();
    QString error;
    m_config = configWorker([&] { return m_store.load(m_applications, &error); });
    if (!error.isEmpty()) reportError(error);
    // The login entry is owned by the OS and can change outside the app.
    // Show what is actually installed rather than a stale saved flag; the
    // next saved change records it.
    auto general = m_config.value(QStringLiteral("general")).toObject();
    general.insert(QStringLiteral("startOnLogin"), m_backend->startOnLogin());
    m_config.insert(QStringLiteral("general"), general);
    m_backend->configureTrigger(m_config.value(QStringLiteral("trigger")).toObject());
    m_dispatcher.arcade().apply(m_config.value("link").toObject());
    emit configChanged();
    emit currentDeckChanged();
}

void WheelController::setSoundPlayer(ArcadeLink::ArcadeSound *player)
{
    m_sounds.setPlayer(player);
    m_sounds.apply(m_config.value(QStringLiteral("sound")).toObject());
}

void WheelController::setOverlayView(QQuickView *view)
{
    m_overlay = view;
    connect(view, &QQuickWindow::frameSwapped, this, [this] {
        if (!m_visible || !m_revealOnFrame) return;
        m_revealOnFrame = false;
        // PERF-3: openOverlay() started the clock; this is the first frame of the shown wheel.
        FirstFrame::record(m_openClock.elapsed());
        // Map the input surface before warping. A pre-map warp leaves Wayland
        // pointer focus on the underlying app until the next physical motion,
        // which also sends wheel events to that app.
        m_openClock.restart();
        m_waitingForCenter = m_backend->movePointer(
            QPointF(m_overlay->screen()->geometry().topLeft()) + m_origin);
        m_pointerWarped = m_waitingForCenter;
        m_lastPointer = m_origin;
        setSelectedIndex(-1);
        m_revealed = true;
        emit overlayRevealedChanged(); }, Qt::QueuedConnection);
    connect(view, &QQuickView::widthChanged, this, &WheelController::updateOverlayGeometry);
    connect(view, &QQuickView::heightChanged, this, &WheelController::updateOverlayGeometry);
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] { cancelTrigger(); });
}

QJsonArray WheelController::decks() const
{
    return m_config.value(QStringLiteral("decks")).toArray();
}

QJsonObject WheelController::deckAt(int index) const
{
    const auto all = decks();
    return index >= 0 && index < all.size() ? all.at(index).toObject() : QJsonObject{};
}

int WheelController::deckIndexById(const QString &id) const
{
    const auto all = decks();
    for (int i = 0; i < all.size(); ++i)
        if (all.at(i).toObject().value(QStringLiteral("id")).toString() == id) return i;
    return -1;
}

QVariantMap WheelController::currentDeck() const
{
    auto deck = deckAt(m_deckIndex).toVariantMap();
    auto actions = deck.value("actions").toList();
    for (auto &value : actions) {
        auto action = value.toMap();
        if (action.value("type").toString() == "application") {
            const QString icon = action.value("icon").toString();
            if (icon.isEmpty() || (QDir::isAbsolutePath(icon) && !QFileInfo::exists(icon))) {
                const QString desktopId = action.value("payload").toMap().value("desktopId").toString();
                for (const auto &app : m_applications) {
                    if (app.id == desktopId && !app.icon.isEmpty()) {
                        action.insert("icon", app.icon);
                        value = action;
                        break;
                    }
                }
            }
            continue;
        }
        if (action.value("type").toString() != "arcade") continue;
        const auto info = arcadeActionInfo(action);
        action.insert("unavailableReason", info.value("reason"));
        action.insert("outbound", info.value("outbound"));
        action.insert("preview", info.value("preview"));
        value = action;
    }
    deck.insert("actions", actions);
    return deck;
}

int WheelController::deckCount() const
{
    return decks().size();
}

QVariantList WheelController::applications() const
{
    QVariantList items;
    items.reserve(m_applications.size());
    for (const auto &app : m_applications)
        items.append(QVariantMap{{QStringLiteral("id"), app.id},
                                 {QStringLiteral("name"), app.name},
                                 {QStringLiteral("icon"), app.icon},
                                 {QStringLiteral("description"), app.description}});
    return items;
}

void WheelController::pressTrigger()
{
    if (m_pressed || m_recordingShortcut) return;
    emit shortcutUsed();
    if (m_visible) cancelTrigger();
    m_mode = Mode::Hold;
    m_pressed = true;
    m_triggerPressClock.restart();
    const int threshold = std::clamp(m_config.value(QStringLiteral("trigger")).toObject().value(QStringLiteral("holdThresholdMs")).toInt(), 0, 1000);
    if (threshold == 0) openOverlay();
    else m_holdTimer.start(threshold);
}

void WheelController::releaseTrigger()
{
    if (m_mode == Mode::Preview) {
        cancelTrigger();
        return;
    }
    if (!m_pressed) return;
    m_pressed = false;
    m_holdTimer.stop();
    if (m_centerClicks > 0 && !m_centerPressed) {
        finishCenterClicks();
        if (!m_visible) return;
    }
    const QString shortcut = m_config.value(QStringLiteral("trigger")).toObject().value(QStringLiteral("shortcut")).toString();
    const QKeySequence sequence(shortcut, QKeySequence::PortableText);
    const bool muteKey = (!sequence.isEmpty() && sequence[0].key() == Qt::Key_VolumeMute) || shortcut.compare(QStringLiteral("XF86AudioMute"), Qt::CaseInsensitive) == 0;
    if (m_mode == Mode::Hold && muteKey && m_triggerPressClock.isValid() && m_triggerPressClock.elapsed() < 35) {
        // A consumer-control pulse contains no usable physical release edge.
        // Keep hold semantics; never silently substitute a click/toggle mode.
        cancelTrigger();
        m_triggerStatus = QStringLiteral("Volume Mute sends an immediate release on this keyboard. Use a key that reports a hold, such as Alt+Space.");
        emit triggerStatusChanged();
        return;
    }
    if (m_visible && m_mode == Mode::Hold) executeSelection(m_selectedIndex);
}

void WheelController::showWheel()
{
    if (m_visible && m_mode == Mode::Click) {
        cancelTrigger();
        return;
    }
    cancelTrigger();
    m_mode = Mode::Click;
    openOverlay();
}

void WheelController::previewOverlay()
{
    cancelTrigger();
    m_mode = Mode::Preview;
    openOverlay();
}

void WheelController::activateSlot(int index)
{
    if (!m_visible) return;
    if (m_mode == Mode::Preview) return;
    m_pressed = false;
    m_holdTimer.stop();
    executeSelection(index);
}

void WheelController::executeSelection(int index)
{
    const auto actions = deckAt(m_deckIndex).value(QStringLiteral("actions")).toArray();
    const QJsonObject action = index >= 0 && index < actions.size() ? actions.at(index).toObject() : QJsonObject{};
    m_sounds.released(WheelSounds::releaseFor(index, action, action.isEmpty() ? QString() : m_dispatcher.unavailableReason(action)));
    if (action.value("type").toString() == "arcade" && !m_dispatcher.unavailableReason(action).isEmpty()) {
        hideOverlay();
        return;
    }
    executeActions(action.isEmpty() ? QJsonArray{} : QJsonArray{action});
}

void WheelController::executeActions(const QJsonArray &actions)
{
    m_pressed = false;
    m_holdTimer.stop();
    hideOverlay();
    if (actions.isEmpty()) return;
    // Execution never waits for the exit animation. Keep its selection visible
    // only for the short visual collapse, then release the native surface.
    // Screen captures are the exception: they would record the fading wheel.
    QTimer::singleShot(capturesScreen(actions) ? kScreenCaptureDelayMs : 0, this, [this, actions] {
        QStringList errors;
        const bool focus = m_config.value(QStringLiteral("behaviour")).toObject().value(QStringLiteral("focusExisting")).toBool(true);
        for (const auto &value : actions) {
            const auto action = value.toObject();
            if (action.value(QStringLiteral("type")).toString() == QStringLiteral("none")) continue;
            QString error;
            if (!m_dispatcher.execute(action, focus, &error))
                errors << (action.value("type").toString() == "arcade" ? error : action.value(QStringLiteral("name")).toString() + QStringLiteral(": ") + error);
        }
        if (!errors.isEmpty()) {
            const QString message = errors.join(QLatin1Char('\n'));
            reportError(message);
            emit actionFailed(message);
        }
    });
}

void WheelController::cancelTrigger()
{
    m_holdTimer.stop();
    m_pressed = false;
    hideOverlay();
}

void WheelController::openOverlay()
{
    if (m_visible || !m_overlay) return;
    m_dispatcher.arcade().refreshClipboard();
    const QPointF cursor = m_backend->cursorPosition();
    m_pointerBefore = cursor;
    m_pointerWarped = false;
    const QList<QScreen *> screens = QGuiApplication::screens();
    QList<QRect> layout;
    for (QScreen *candidate : screens) layout.append(candidate->geometry());
    const int monitor = WheelLogic::screenIndexFor(layout, cursor);
    QScreen *screen = monitor >= 0 ? screens.at(monitor) : QGuiApplication::primaryScreen();
    if (!screen) return;
    m_closeTimer.stop();
    if (m_overlay->screen() != screen) m_overlay->setScreen(screen);
    if (m_overlay->geometry() != screen->geometry()) m_overlay->setGeometry(screen->geometry());
    QString error;
    if (!m_backend->prepareOverlay(m_overlay, &error)) {
        reportError(error);
        m_pressed = false;
        return;
    }
    updateOverlayGeometry();
    m_lastPointer = m_origin;
    m_scrollClock.invalidate();
    setSelectedIndex(-1);
    m_openClock.restart();
    m_waitingForCenter = false;
    m_visible = true;
    m_backend->setOverlayOpen(true);
    m_revealed = false;
    m_revealOnFrame = true;
    emit overlayRevealedChanged();
    // The QML scene stays loaded and receives an explicit opened change on
    // every invocation, including reopen during the previous exit animation.
    if (!m_overlay->isVisible()) m_overlay->show();
    emit overlayVisibleChanged();
    m_overlay->requestUpdate();
    if (m_mode != Mode::Preview) m_sounds.opened();
}

void WheelController::updateOverlayGeometry()
{
    if (!m_overlay) return;
    m_visualCenter = QPointF(m_overlay->width() / 2.0, m_overlay->height() / 2.0);
    m_origin = m_visualCenter;
    emit geometryChanged();
}

void WheelController::hideOverlay()
{
    cancelCenterGesture();
    if (!m_visible) return;
    m_visible = false;
    m_backend->setOverlayOpen(false);
    m_revealed = false;
    m_revealOnFrame = false;
    emit overlayRevealedChanged();
    m_waitingForCenter = false;
    // Put the pointer back where the user had it. This runs before the chosen
    // action does, so an action that moves the pointer on purpose still wins.
    if (m_pointerWarped) {
        m_pointerWarped = false;
        m_backend->movePointer(m_pointerBefore);
    }
    // A bounded fallback also closes the surface if the renderer is suspended.
    m_closeTimer.start(240);
    emit overlayVisibleChanged();
}

void WheelController::finishClose()
{
    if (m_visible) return; // Ignore a stale animation completion after reopen.
    m_closeTimer.stop();
    if (m_overlay) m_overlay->hide();
    setSelectedIndex(-1);
}

void WheelController::clearError()
{
    m_lastError.clear();
    emit lastErrorChanged();
}

void WheelController::setSelectedIndex(int index)
{
    if (m_selectedIndex == index) return;
    m_selectedIndex = index;
    emit selectedIndexChanged();
    if (m_visible && m_mode != Mode::Preview) m_sounds.hovered(index);
}

void WheelController::pointerMoved(qreal localX, qreal localY)
{
    if (!m_visible) return;
    if ((m_centerPressed || m_centerClicks > 0) && !inCenter(localX, localY)) cancelCenterGesture();
    const QPointF pointer(localX, localY);
    if (m_waitingForCenter) {
        if (std::hypot(pointer.x() - m_origin.x(), pointer.y() - m_origin.y()) > 32 &&
            m_openClock.elapsed() < 50) return;
        m_waitingForCenter = false;
    }
    m_lastPointer = pointer;
    const auto behaviour = m_config.value(QStringLiteral("behaviour")).toObject();
    const qreal deadZone = std::clamp(behaviour.value(QStringLiteral("deadZone")).toDouble(64.0), 20.0, 180.0);
    const qreal sensitivity = std::clamp(behaviour.value(QStringLiteral("selectionSensitivity")).toDouble(1.0), 0.5, 2.0);
    const int count = deckAt(m_deckIndex).value(QStringLiteral("actions")).toArray().size();
    setSelectedIndex(WheelLogic::selectedSlot(m_lastPointer, m_origin, count, deadZone / sensitivity));
}

void WheelController::scrollDeck(int steps)
{
    if (!m_visible || deckCount() <= 1 || steps == 0) return;
    const auto behaviour = m_config.value(QStringLiteral("behaviour")).toObject();
    const int cooldown = std::clamp(behaviour.value(QStringLiteral("scrollCooldownMs")).toInt(110), 0, 500);
    if (m_scrollClock.isValid() && m_scrollClock.elapsed() < cooldown) return;
    m_scrollClock.restart();
    const int next = WheelLogic::scrollIndex(m_deckIndex, deckCount(), steps,
                                             behaviour.value(QStringLiteral("wrapDecks")).toBool(true),
                                             behaviour.value(QStringLiteral("scrollReverse")).toBool(false));
    if (next == m_deckIndex) return;
    cancelCenterGesture();
    m_deckIndex = next;
    emit currentDeckChanged();
    m_sounds.deckChanged();
    pointerMoved(m_lastPointer.x(), m_lastPointer.y());
}

void WheelController::selectDeck(int index)
{
    if (index < 0 || index >= deckCount() || index == m_deckIndex) return;
    m_deckIndex = index;
    emit currentDeckChanged();
    if (m_visible) {
        m_sounds.deckChanged();
        pointerMoved(m_lastPointer.x(), m_lastPointer.y());
    }
}

bool WheelController::commit(QJsonObject updated, bool triggerChanged, Persist persist)
{
    if (m_persisting) {
        reportError(QStringLiteral("A settings save is in progress. Try again in a moment."));
        return false;
    }
    QString error;
    updated = ConfigStore::normalize(updated, &error);
    if (updated.isEmpty()) {
        reportError(error);
        return false;
    }
    if (persist == Persist::Coalesced) {
        m_savePending = true;
        m_saveTimer.start();
    } else {
        const QScopedValueRollback<bool> saving(m_persisting, true);
        if (persist != Persist::Prepared && !configWorker([&] { return m_store.save(updated, &error); })) {
            reportError(error);
            return false;
        }
        // This write also contains any coalesced change still waiting.
        m_savePending = false;
        m_saveTimer.stop();
    }
    m_config = updated;
    // Undo puts the decks back as they were, so a later deck edit ends it instead of being thrown away with it.
    if (!m_undoDecks.isEmpty() && decks() != m_undoAfter) forgetDeckUndo();
    m_deckIndex = std::clamp(m_deckIndex, 0, std::max(0, deckCount() - 1));
    m_dispatcher.arcade().apply(m_config.value("link").toObject());
    m_sounds.apply(m_config.value(QStringLiteral("sound")).toObject());
    if (triggerChanged) m_backend->configureTrigger(m_config.value(QStringLiteral("trigger")).toObject());
    emit configChanged();
    emit currentDeckChanged();
    return true;
}

static bool isEmptyAction(const QJsonObject &action)
{
    const QString type = action.value(QStringLiteral("type")).toString();
    return type.isEmpty() || type == QLatin1String("none");
}

void WheelController::offerDeckUndo(const QJsonArray &before, int deckIndex, const QString &message)
{
    m_undoDecks = before;
    m_undoAfter = decks();
    m_undoDeckIndex = deckIndex;
    emit deckUndoChanged();
    emit deckChangeUndoable(message);
}

void WheelController::forgetDeckUndo()
{
    if (m_undoDecks.isEmpty()) return;
    m_undoDecks = {};
    m_undoAfter = {};
    emit deckUndoChanged();
}

bool WheelController::undoDeckChange()
{
    if (m_undoDecks.isEmpty()) return false;
    const int index = m_undoDeckIndex;
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), m_undoDecks);
    if (!commit(updated)) return false;
    forgetDeckUndo();
    selectDeck(index);
    return true;
}

void WheelController::updateSetting(const QString &section, const QString &key, const QVariant &value)
{
    if (section != QStringLiteral("general") && section != QStringLiteral("trigger") &&
        section != QStringLiteral("appearance") && section != QStringLiteral("behaviour") &&
        section != QStringLiteral("centerGestures") && section != QStringLiteral("link") &&
        section != QStringLiteral("sound")) return;
    if (key.isEmpty()) return;
    const bool loginSetting = section == QStringLiteral("general") && key == QStringLiteral("startOnLogin");
    const bool wasStartingOnLogin = loginSetting && m_backend->startOnLogin();
    if (loginSetting) {
        QString error;
        if (!m_backend->setStartOnLogin(value.toBool(), &error)) {
            reportError(error);
            return;
        }
    }
    auto updated = m_config;
    auto object = updated.value(section).toObject();
    // Sounds: "same" (or nothing) follows the setting for all Arcade apps.
    if (section == QStringLiteral("sound") && (!value.isValid() || value.isNull() || value == QVariant(QStringLiteral("same"))))
        object.remove(key);
    else
        object.insert(key, QJsonValue::fromVariant(value));
    updated.insert(section, object);
    // Hold timing is local to the controller; changing it must not tear down
    // the global shortcut while the slider is moving.
    const bool saved = commit(updated, section == QStringLiteral("trigger") && key != QStringLiteral("holdThresholdMs"),
                              loginSetting || section == QStringLiteral("link") ? Persist::Now : Persist::Coalesced);
    // Keep the OS entry and the saved flag in agreement.
    if (!saved && loginSetting) m_backend->setStartOnLogin(wasStartingOnLogin, nullptr);
    if (saved && section == QStringLiteral("trigger") && key == QStringLiteral("holdThresholdMs"))
        m_backend->setTriggerHoldThreshold(value.toInt());
}

void WheelController::setDeckName(const QString &deckId, const QString &name)
{
    const int index = deckIndexById(deckId);
    if (index < 0 || name.trimmed().isEmpty()) return;
    auto updated = m_config;
    auto all = decks();
    auto deck = all.at(index).toObject();
    deck.insert(QStringLiteral("name"), name.trimmed());
    all.replace(index, deck);
    updated.insert(QStringLiteral("decks"), all);
    commit(updated);
}

void WheelController::createDeck()
{
    auto updated = m_config;
    auto all = decks();
    QJsonArray actions;
    for (int i = 0; i < 6; ++i) actions.append(ConfigStore::emptyAction());
    all.append(QJsonObject{{QStringLiteral("id"), ConfigStore::freshId()},
                           {QStringLiteral("name"), QStringLiteral("New deck")},
                           {QStringLiteral("actions"), actions}});
    updated.insert(QStringLiteral("decks"), all);
    commit(updated);
    selectDeck(all.size() - 1);
}

void WheelController::duplicateDeck(const QString &deckId)
{
    const int index = deckIndexById(deckId);
    if (index < 0) return;
    auto updated = m_config;
    auto all = decks();
    auto copy = all.at(index).toObject();
    copy.insert(QStringLiteral("id"), ConfigStore::freshId());
    copy.insert(QStringLiteral("name"), copy.value(QStringLiteral("name")).toString() + QStringLiteral(" copy"));
    auto actions = copy.value(QStringLiteral("actions")).toArray();
    for (int i = 0; i < actions.size(); ++i) {
        auto action = actions.at(i).toObject();
        action.insert(QStringLiteral("id"), ConfigStore::freshId());
        actions.replace(i, action);
    }
    copy.insert(QStringLiteral("actions"), actions);
    all.insert(index + 1, copy);
    updated.insert(QStringLiteral("decks"), all);
    commit(updated);
    selectDeck(index + 1);
}

void WheelController::deleteDeck(const QString &deckId)
{
    auto all = decks();
    if (all.size() <= 1) return;
    const int index = deckIndexById(deckId);
    if (index < 0) return;
    const auto before = all;
    const QString name = all.at(index).toObject().value(QStringLiteral("name")).toString();
    all.removeAt(index);
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), all);
    const int previous = m_deckIndex;
    if (m_deckIndex >= index && m_deckIndex > 0) --m_deckIndex;
    if (!commit(updated)) {
        m_deckIndex = previous; // Nothing was deleted.
        return;
    }
    offerDeckUndo(before, index, QStringLiteral("Deleted “%1”.").arg(name));
}

void WheelController::moveDeck(int from, int to)
{
    auto all = decks();
    if (from < 0 || from >= all.size() || to < 0 || to >= all.size() || from == to) return;
    const auto activeId = deckAt(m_deckIndex).value(QStringLiteral("id")).toString();
    const auto moved = all.takeAt(from);
    all.insert(to, moved);
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), all);
    commit(updated);
    selectDeck(deckIndexById(activeId));
}

void WheelController::resizeDeck(const QString &deckId, int size)
{
    const int index = deckIndexById(deckId);
    if (index < 0) return;
    size = std::clamp(size, 4, 8);
    auto all = decks();
    const auto before = all;
    auto deck = all.at(index).toObject();
    auto actions = deck.value(QStringLiteral("actions")).toArray();
    int lost = 0;
    // Going back to a larger size right after a smaller one brings the cut actions back too.
    const auto cut = m_undoDecks.at(index).toObject();
    const auto kept = cut.value(QStringLiteral("id")) == deck.value(QStringLiteral("id")) ? cut.value(QStringLiteral("actions")).toArray() : QJsonArray{};
    while (actions.size() < size) actions.append(actions.size() < kept.size() ? kept.at(actions.size()) : QJsonValue(ConfigStore::emptyAction()));
    while (actions.size() > size)
        if (!isEmptyAction(actions.takeAt(actions.size() - 1).toObject())) ++lost;
    deck.insert(QStringLiteral("actions"), actions);
    all.replace(index, deck);
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), all);
    if (commit(updated) && lost > 0)
        offerDeckUndo(before, index, lost == 1 ? QStringLiteral("Removed 1 action.") : QStringLiteral("Removed %1 actions.").arg(lost));
}

bool WheelController::setAction(const QString &deckId, int slot, const QVariantMap &action)
{
    const int index = deckIndexById(deckId);
    if (index < 0) return false;
    auto all = decks();
    const auto before = all;
    auto deck = all.at(index).toObject();
    auto actions = deck.value(QStringLiteral("actions")).toArray();
    if (slot < 0 || slot >= actions.size()) return false;
    auto replacement = QJsonObject::fromVariantMap(action);
    replacement.insert(QStringLiteral("id"), actions.at(slot).toObject().value(QStringLiteral("id")).toString());
    if (!replacement.value(QStringLiteral("payload")).isObject())
        replacement.insert(QStringLiteral("payload"), QJsonObject{});
    const auto cleared = actions.at(slot).toObject();
    actions.replace(slot, replacement);
    deck.insert(QStringLiteral("actions"), actions);
    all.replace(index, deck);
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), all);
    if (!commit(updated)) return false;
    if (isEmptyAction(replacement) && !isEmptyAction(cleared))
        offerDeckUndo(before, index, QStringLiteral("Cleared “%1”.").arg(cleared.value(QStringLiteral("name")).toString()));
    return true;
}

bool WheelController::beginLinkAction(const QVariantMap &draft, const QString &sourceName)
{
    if (linkPending()) return false;
    m_linkDraft = draft;
    m_linkSource = sourceName;
    emit linkDraftChanged();
    emit settingsRequested();
    return true;
}

void WheelController::finishLinkAction(bool saved, const QString &where)
{
    if (!linkPending()) return;
    m_linkDraft.clear();
    m_linkSource.clear();
    emit linkDraftChanged();
    emit linkActionFinished(saved, where);
}

void WheelController::moveAction(const QString &deckId, int from, int to)
{
    const int index = deckIndexById(deckId);
    if (index < 0) return;
    auto all = decks();
    auto deck = all.at(index).toObject();
    auto actions = deck.value(QStringLiteral("actions")).toArray();
    if (from < 0 || from >= actions.size() || to < 0 || to >= actions.size() || from == to) return;
    const auto moved = actions.takeAt(from);
    actions.insert(to, moved);
    deck.insert(QStringLiteral("actions"), actions);
    all.replace(index, deck);
    auto updated = m_config;
    updated.insert(QStringLiteral("decks"), all);
    commit(updated);
}

QString WheelController::actionUnavailableReason(const QVariantMap &action) const
{
    return m_dispatcher.unavailableReason(QJsonObject::fromVariantMap(action));
}

void WheelController::refreshApplications()
{
    // Apps installed since the last scan may bring icons Qt has not seen.
    IconTheme::reloadSearchPaths();
    ++m_iconGeneration;
    m_applications = m_backend->applications();
    std::sort(m_applications.begin(), m_applications.end(), [](const auto &a, const auto &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    m_dispatcher.setApplications(m_applications);
    emit applicationsChanged();
}

static QString pickerFrecencyPath(const QString &settingsPath)
{
    return QFileInfo(settingsPath).absoluteDir().filePath(QStringLiteral("picker-frecency.json"));
}

static QByteArray readSmallFile(const QString &path, qint64 limit)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return {};
    return file.readAll();
}

QVariantMap WheelController::applicationSuggestions(const QString &deckId, int limit) const
{
    QStringList onDeck;
    const int index = deckIndexById(deckId);
    if (index >= 0)
        for (const QJsonValue &value : decks().at(index).toObject().value(QStringLiteral("actions")).toArray()) {
            const QJsonObject action = value.toObject();
            if (action.value(QStringLiteral("type")).toString() == QLatin1String("application"))
                onDeck.append(action.value(QStringLiteral("payload")).toObject().value(QStringLiteral("desktopId")).toString());
        }
    // Control's snapshot sits in the search folder next to Link's registry (Link 1.4).
    QDir registry(m_dispatcher.arcade().locations().registry);
    const QString searchDir = registry.cdUp() ? registry.filePath(QStringLiteral("search"))
                                              : QDir(m_dispatcher.arcade().locations().registry).filePath(QStringLiteral("../search"));
    const auto control = AppSuggestions::controlScores(
        readSmallFile(QDir(searchDir).filePath(QStringLiteral("arcade.control.json")), 4 * 1024 * 1024), m_applications);
    QSet<QString> installed;
    for (const auto &app : m_applications) installed.insert(app.id);
    auto picker = AppSuggestions::pickerScores(
        QJsonDocument::fromJson(readSmallFile(pickerFrecencyPath(m_store.path()), 256 * 1024)).object(),
        QDateTime::currentMSecsSinceEpoch());
    for (auto it = picker.begin(); it != picker.end();)
        it = installed.contains(it.key()) ? std::next(it) : picker.erase(it);
    QVariantMap result;
    const auto ranks = AppSuggestions::top(AppSuggestions::blend(control, picker), onDeck, std::clamp(limit, 0, 24));
    for (auto it = ranks.cbegin(); it != ranks.cend(); ++it) result.insert(it.key(), it.value());
    return result;
}

void WheelController::notePickedApplication(const QString &id)
{
    if (id.isEmpty()) return;
    const QString path = pickerFrecencyPath(m_store.path());
    const auto picks = AppSuggestions::notePick(QJsonDocument::fromJson(readSmallFile(path, 256 * 1024)).object(), id,
                                                QDateTime::currentMSecsSinceEpoch());
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(picks).toJson(QJsonDocument::Compact));
    file.commit();
}

void WheelController::setPeerEnabled(const QString &app, bool enabled)
{
    if (!AppMetadata::apps().contains(app) && app != ArcadeLink::Ids::Tools) return;
    auto peers = m_config.value("link").toObject().value("disabledPeers").toArray();
    for (int i = peers.size() - 1; i >= 0; --i)
        if (peers.at(i).toString() == app) peers.removeAt(i);
    if (!enabled) peers.append(app);
    updateSetting("link", "disabledPeers", peers.toVariantList());
}

void WheelController::getArcadeApp(const QString &app)
{
    if (!AppMetadata::apps().contains(app) && app != ArcadeLink::Ids::Tools) return;
    if (!m_dispatcher.arcade().requestInstall(app))
        QDesktopServices::openUrl(QUrl(AppMetadata::releasesUrl(app)));
}

QVariantMap WheelController::linkDiagnostics() const
{
    return {{"registry", m_dispatcher.arcade().locations().registry}, {"endpoint", m_linkEndpointState}, {"lastError", m_linkLastError}};
}

QString WheelController::peerDisplayName(const QString &app) const
{
    return m_dispatcher.arcade().manifestFor(app).value("name").toString(AppMetadata::appName(app));
}

void WheelController::setLinkDiagnostics(const QString &endpoint, const QString &error)
{
    m_linkEndpointState = endpoint;
    m_linkLastError = error;
    emit linkDiagnosticsChanged();
}

void WheelController::cancelLinkJob(const QString &job) { m_dispatcher.arcade().cancel(job); }

void WheelController::dismissLinkJobs()
{
    for (int i = m_linkJobs.size() - 1; i >= 0; --i)
        if (!m_linkJobs[i].toMap().value("running").toBool()) m_linkJobs.removeAt(i);
    emit linkJobsChanged();
}

QVariantMap WheelController::arcadeActionInfo(const QVariantMap &slot) const
{
    const auto payload = QJsonObject::fromVariantMap(slot.value("payload").toMap());
    const auto action = WheelInvoke::actionFor(m_dispatcher.arcade().manifestFor(payload.value("app").toString()), payload);
    const auto effects = action.value("effects").toArray();
    const bool outbound = effects.contains("sends-to-device") || effects.contains("network") || effects.contains("uploads-content") || action.value("privacy").toString() == "cloud" || action.value("privacy").toString() == "network";
    return {{"reason", actionUnavailableReason(slot)}, {"outbound", outbound}, {"preview", payload.value("input").toString("none")}, {"glyph", QStringLiteral("qrc:/assets/arcade/%1.svg").arg(payload.value("app").toString())}};
}

QString WheelController::localPath(const QString &urlOrPath)
{
    const QUrl url(urlOrPath);
    return url.isLocalFile() ? url.toLocalFile() : urlOrPath;
}

bool WheelController::importConfig(const QString &urlOrPath)
{
    if (m_persisting) {
        reportError(QStringLiteral("A settings save is in progress."));
        return false;
    }
    QJsonObject imported;
    QString error;
    {
        const QScopedValueRollback<bool> saving(m_persisting, true);
        if (!configWorker([&] {
                if (!m_store.importFrom(localPath(urlOrPath), &imported, &error)) return false;
                if (m_savePending && !m_store.save(m_config, &error)) return false;
                QString backup;
                if (!m_store.backupCurrent(&backup, &error)) {
                    error = QStringLiteral("Couldn't back up current settings; import was not applied: %1").arg(error);
                    return false;
                }
                return m_store.save(imported, &error);
            })) {
            reportError(error);
            return false;
        }
    }
    if (!commit(imported, true, Persist::Prepared)) return false;
    // A later import that works must not leave the earlier failure in --status.
    clearError();
    applyStartOnLogin();
    return true;
}

bool WheelController::exportConfig(const QString &urlOrPath)
{
    QString error;
    const auto snapshot = m_config;
    if (configWorker([&] { return m_store.exportTo(snapshot, localPath(urlOrPath), &error); })) return true;
    reportError(error);
    return false;
}

void WheelController::resetDefaults()
{
    if (commit(ConfigStore::defaults(m_applications), true)) applyStartOnLogin();
    selectDeck(0);
}

void WheelController::applyStartOnLogin()
{
    // Import and reset replace the saved flag wholesale; make the OS login
    // entry follow it, or record the real state if the OS refuses.
    const bool wanted = m_config.value(QStringLiteral("general")).toObject().value(QStringLiteral("startOnLogin")).toBool();
    if (wanted == m_backend->startOnLogin()) return;
    QString error;
    if (m_backend->setStartOnLogin(wanted, &error)) return;
    reportError(error);
    auto updated = m_config;
    auto general = updated.value(QStringLiteral("general")).toObject();
    general.insert(QStringLiteral("startOnLogin"), m_backend->startOnLogin());
    updated.insert(QStringLiteral("general"), general);
    commit(updated);
}

void WheelController::reportError(const QString &error)
{
    if (error.isEmpty()) return;
    m_lastError = error;
    emit lastErrorChanged();
}

QString WheelController::shortcutFromKey(int key, int modifiers) const
{
    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt ||
        key == Qt::Key_Meta || key == Qt::Key_AltGr || key == Qt::Key_unknown) return {};
    const auto mods = Qt::KeyboardModifiers(modifiers) &
                      (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    QString sequence = QKeySequence(QKeyCombination(mods, Qt::Key(key))).toString(QKeySequence::PortableText);
    if (key == Qt::Key_Plus && sequence.endsWith(QLatin1Char('+'))) sequence.chop(1), sequence += QStringLiteral("Plus");
    return sequence;
}

namespace {
// Qt's portable text calls the Command key "Ctrl" and the Control key "Meta"
// on macOS; the kit always names physical keys ("Ctrl" is Control, "Super"
// is Command or the Windows key).
QString swapModifierNames(const QString &sequence, bool toKit)
{
    QStringList parts = sequence.split(QLatin1Char('+'));
    for (QString &part : parts) {
#ifdef Q_OS_MACOS
        if (part == QStringLiteral("Ctrl")) part = toKit ? QStringLiteral("Super") : QStringLiteral("Meta");
        else if (part == QStringLiteral("Meta") && toKit) part = QStringLiteral("Ctrl");
        else if (part == QStringLiteral("Super") && !toKit) part = QStringLiteral("Ctrl");
#else
        if (toKit && part == QStringLiteral("Meta")) part = QStringLiteral("Super");
        else if (!toKit && part == QStringLiteral("Super")) part = QStringLiteral("Meta");
#endif
        if (!toKit && part == QStringLiteral("Enter")) part = QStringLiteral("Return");
        else if (toKit && part == QStringLiteral("Return")) part = QStringLiteral("Enter");
        else if (toKit && part == QStringLiteral("Del")) part = QStringLiteral("Delete");
    }
    return parts.join(QLatin1Char('+'));
}
} // namespace

QString WheelController::shortcutFromKit(const QString &sequence) const
{
    if (sequence.isEmpty()) return {};
    const QKeySequence keys = QKeySequence::fromString(swapModifierNames(sequence, false), QKeySequence::PortableText);
    if (keys.count() != 1) return {};
    return shortcutFromKey(keys[0].key(), int(keys[0].keyboardModifiers()));
}

QString WheelController::shortcutFromAccelerator(const QString &accelerator) const
{
    static const QHash<QString, QString> names{{"Slash", "/"}, {"Backslash", "\\"}, {"BracketLeft", "["}, {"BracketRight", "]"}, {"Quote", "'"}, {"Backquote", "`"}, {"Minus", "-"}, {"Equal", "="}, {"Semicolon", ";"}, {"Comma", ","}, {"Period", "."}, {"PageUp", "PgUp"}, {"PageDown", "PgDown"}, {"PrintScreen", "Print"}};
    QString sequence = accelerator;
    const QString key = sequence.section('+', -1);
    if (names.contains(key)) sequence = sequence.left(sequence.size() - key.size()) + names.value(key);
    return shortcutFromKit(sequence);
}

QString WheelController::shortcutForKit(const QString &shortcut) const
{
    return swapModifierNames(shortcut, true);
}

void WheelController::setShortcutRecording(bool recording)
{
    if (m_recordingShortcut == recording) return;
    m_recordingShortcut = recording;
    if (recording) cancelTrigger();
    m_backend->setShortcutRecording(recording);
}

bool WheelController::applyShortcut(const QString &shortcut, bool overrideConflict)
{
    m_shortcutFailureCode = QStringLiteral("denied");
    const QString validationError = m_backend->shortcutValidationError(shortcut);
    if (!validationError.isEmpty()) {
        m_shortcutConflict.clear();
        m_shortcutPeerConflict = false;
        emit shortcutConflictChanged();
        reportError(validationError);
        return false;
    }
    // Link 1.4: another Arcade app first ("Arcade Find already uses F8."), then the OS sheet and held chords.
    const QString current = m_config.value(QStringLiteral("trigger")).toObject().value(QStringLiteral("shortcut")).toString();
    const auto conflict = m_dispatcher.arcade().shortcutCheck(shortcut, current.isEmpty() ? QStringList{} : QStringList{current});
    const bool peer = conflict.kind == ArcadeLink::Hotkeys::ConflictKind::Arcade;
    m_shortcutPeerConflict = peer;
    m_shortcutPeerApp = peer ? conflict.appId : QString();
    m_shortcutPeerAppName = peer ? conflict.appName : QString();
    m_shortcutPeerShortcutId = peer ? conflict.shortcutId : QString();
    m_shortcutConflict = conflict.isConflict() ? conflict.message : QString();
    m_shortcutCanOverwrite = !conflict.isConflict() || conflict.canOverwrite();
    m_shortcutOverwriteLabel = conflict.isConflict() ? conflict.overwriteLabel() : QStringLiteral("Use anyway");
    // The desktop's own list (Hyprland binds, known system keys) when Link has nothing to say.
    if (!conflict.isConflict()) m_shortcutConflict = m_backend->shortcutConflict(shortcut);
    emit shortcutConflictChanged();
    if (!overrideConflict && !m_shortcutConflict.isEmpty()) return false;
    const auto previous = m_config;
    auto updated = m_config;
    auto trigger = updated.value(QStringLiteral("trigger")).toObject();
    trigger.remove(QStringLiteral("preferredTrigger"));
    trigger.insert(QStringLiteral("shortcut"), shortcut.trimmed());
    trigger.insert(QStringLiteral("overrideConflict"), overrideConflict);
    updated.insert(QStringLiteral("trigger"), trigger);
    if (!commit(updated, true)) {
        m_shortcutFailureCode = QStringLiteral("internal");
        return false;
    }
    const auto registration = m_backend->shortcutRegistration();
    if (!registration.value("applied").toBool() && registration.value("via").toString() != u"manual") {
        commit(previous, true);
        m_shortcutFailureCode = QStringLiteral("unavailable");
        reportError(registration.value("hint").toString(QStringLiteral("Couldn't register the shortcut.")));
        return false;
    }
    m_shortcutFailureCode.clear();
    m_shortcutConflict.clear();
    m_shortcutPeerConflict = false;
    emit shortcutConflictChanged();
    return true;
}

bool WheelController::overwriteShortcut(const QString &shortcut)
{
    const QString peer = m_shortcutPeerApp, peerName = m_shortcutPeerAppName, peerShortcut = m_shortcutPeerShortcutId;
    if (!applyShortcut(shortcut, true)) return false;
    if (peer.isEmpty()) return true;
    // The peer lets go off the UI thread; Wheel's trigger was saved above, so bind it again once it has.
    QPointer<WheelController> self(this);
    const auto locations = m_dispatcher.arcade().locations();
    std::thread([self, locations, peer, peerName, peerShortcut, shortcut] {
        const bool released = ArcadeLink::Hotkeys::releaseFromPeer(locations, ArcadeLink::Ids::Wheel, QCoreApplication::applicationVersion(), peer, peerShortcut);
        QMetaObject::invokeMethod(qApp, [self, released, peerName, shortcut] {
            if (!self) return;
            const auto trigger = self->m_config.value(QStringLiteral("trigger")).toObject();
            if (trigger.value(QStringLiteral("shortcut")).toString() != shortcut) return;
            if (released) self->m_backend->configureTrigger(trigger);
            else self->reportError(QStringLiteral("%1 didn't give up %2. Change it in %1, or choose another.").arg(peerName, shortcut));
        });
    }).detach();
    return true;
}

bool WheelController::clearShortcut()
{
    auto updated = m_config;
    auto trigger = updated.value(QStringLiteral("trigger")).toObject();
    trigger.remove(QStringLiteral("preferredTrigger"));
    trigger.insert(QStringLiteral("shortcut"), QString());
    trigger.insert(QStringLiteral("overrideConflict"), false);
    updated.insert(QStringLiteral("trigger"), trigger);
    if (!commit(updated, true)) return false;
    m_shortcutConflict.clear();
    m_shortcutPeerConflict = false;
    m_shortcutCanOverwrite = false;
    emit shortcutConflictChanged();
    return true;
}

namespace {
bool validCenterGesture(const QString &gesture)
{
    return gesture == QStringLiteral("singleClick") || gesture == QStringLiteral("doubleClick") || gesture == QStringLiteral("tripleClick") || gesture == QStringLiteral("longPress");
}
} // namespace

bool WheelController::inCenter(qreal x, qreal y) const
{
    const auto appearance = m_config.value(QStringLiteral("appearance")).toObject();
    const qreal radius = std::clamp(appearance.value("centerRadius").toDouble(56), 32.0, 72.0) * std::clamp(appearance.value("scale").toDouble(1), 0.75, 1.4);
    return std::hypot(x - m_origin.x(), y - m_origin.y()) <= radius;
}

bool WheelController::centerGestureEnabled(const QString &gesture) const
{
    const auto group = m_config.value("centerGestures").toObject().value(gesture).toObject();
    return group.value("enabled").toBool() && !group.value("actions").toArray().isEmpty();
}

bool WheelController::centerPressed(qreal x, qreal y)
{
    if (!m_visible || !inCenter(x, y)) return false;
    if (m_mode == Mode::Preview) return true; // Safe preview never executes groups.
    m_centerClickTimer.stop();
    m_centerPressed = true;
    emit centerGestureChanged();
    if (centerGestureEnabled(QStringLiteral("longPress")))
        m_centerHoldTimer.start(m_config.value("centerGestures").toObject().value("longPressMs").toInt(500));
    return true;
}

void WheelController::centerReleased(qreal x, qreal y)
{
    m_centerHoldTimer.stop();
    if (!m_visible || !m_centerPressed) return;
    m_centerPressed = false;
    emit centerGestureChanged();
    if (!inCenter(x, y)) {
        cancelCenterGesture();
        return;
    }
    ++m_centerClicks;
    const bool triple = centerGestureEnabled(QStringLiteral("tripleClick"));
    const bool doubleClick = centerGestureEnabled(QStringLiteral("doubleClick"));
    if (m_centerClicks >= 3 || (m_centerClicks == 2 && !triple) || (!doubleClick && !triple)) {
        finishCenterClicks();
    } else {
        m_centerClickTimer.start(m_config.value("centerGestures").toObject().value("clickIntervalMs").toInt(280));
    }
}

void WheelController::cancelCenterGesture()
{
    m_centerClickTimer.stop();
    m_centerHoldTimer.stop();
    m_centerClicks = 0;
    if (m_centerPressed) {
        m_centerPressed = false;
        emit centerGestureChanged();
    }
}

void WheelController::finishCenterClicks()
{
    const int clicks = m_centerClicks;
    cancelCenterGesture();
    if (!m_visible || m_mode == Mode::Preview) return;
    if (clicks >= 3 && centerGestureEnabled(QStringLiteral("tripleClick")))
        executeCenterGesture(QStringLiteral("tripleClick"));
    else if (clicks == 2 && centerGestureEnabled(QStringLiteral("doubleClick")))
        executeCenterGesture(QStringLiteral("doubleClick"));
    else if (clicks == 1 && centerGestureEnabled(QStringLiteral("singleClick")))
        executeCenterGesture(QStringLiteral("singleClick"));
    else cancelTrigger();
}

void WheelController::executeCenterGesture(const QString &gesture)
{
    if (!m_visible || m_mode == Mode::Preview || !centerGestureEnabled(gesture)) return;
    executeActions(m_config.value("centerGestures").toObject().value(gesture).toObject().value("actions").toArray());
}

void WheelController::setCenterGesture(const QString &gesture, const QString &name, bool enabled)
{
    if (!validCenterGesture(gesture)) return;
    auto updated = m_config;
    auto gestures = updated.value("centerGestures").toObject();
    auto group = gestures.value(gesture).toObject();
    group.insert("name", name.trimmed());
    group.insert("enabled", enabled);
    gestures.insert(gesture, group);
    updated.insert("centerGestures", gestures);
    cancelCenterGesture();
    commit(updated);
}

void WheelController::setCenterGestureAction(const QString &gesture, int slot, const QVariantMap &action)
{
    if (!validCenterGesture(gesture)) return;
    auto updated = m_config;
    auto gestures = updated.value("centerGestures").toObject();
    auto group = gestures.value(gesture).toObject();
    auto actions = group.value("actions").toArray();
    if (slot < -1 || slot >= actions.size() || (slot == -1 && actions.size() >= 16)) return;
    auto replacement = QJsonObject::fromVariantMap(action);
    replacement.insert("id", slot == -1 ? ConfigStore::freshId() : actions.at(slot).toObject().value("id").toString());
    if (slot == -1) {
        if (actions.isEmpty()) group.insert("enabled", true);
        actions.append(replacement);
    } else actions.replace(slot, replacement);
    group.insert("actions", actions);
    gestures.insert(gesture, group);
    updated.insert("centerGestures", gestures);
    cancelCenterGesture();
    commit(updated);
}

void WheelController::removeCenterGestureAction(const QString &gesture, int slot)
{
    if (!validCenterGesture(gesture)) return;
    auto updated = m_config;
    auto gestures = updated.value("centerGestures").toObject();
    auto group = gestures.value(gesture).toObject();
    auto actions = group.value("actions").toArray();
    if (slot < 0 || slot >= actions.size()) return;
    actions.removeAt(slot);
    group.insert("actions", actions);
    gestures.insert(gesture, group);
    updated.insert("centerGestures", gestures);
    cancelCenterGesture();
    commit(updated);
}

void WheelController::moveCenterGestureAction(const QString &gesture, int from, int to)
{
    if (!validCenterGesture(gesture)) return;
    auto updated = m_config;
    auto gestures = updated.value("centerGestures").toObject();
    auto group = gestures.value(gesture).toObject();
    auto actions = group.value("actions").toArray();
    if (from < 0 || to < 0 || from >= actions.size() || to >= actions.size() || from == to) return;
    actions.insert(to, actions.takeAt(from));
    group.insert("actions", actions);
    gestures.insert(gesture, group);
    updated.insert("centerGestures", gestures);
    cancelCenterGesture();
    commit(updated);
}

QString WheelController::logsPath() const
{
    // Where main.cpp captures stderr (the folder the manifest advertises).
    return WheelPaths::logsDir();
}

QString WheelController::channel() const
{
    static const QString cached = [] {
        QJsonObject receipt; // a missing receipt reads as empty: not installed
        if (!ArcadeLink::ReceiptStore::discover().read(QStringLiteral("arcade.wheel"), &receipt)) return QString();
        return receipt.value(QStringLiteral("channel")).toString();
    }();
    return cached;
}

void WheelController::openLogsFolder()
{
    QDir().mkpath(logsPath());
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(logsPath())))
        reportError(QStringLiteral("Couldn't open the logs folder. It is %1.").arg(QDir::toNativeSeparators(logsPath())));
}

void WheelController::openUserGuide()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/qa-p1/arcade-wheel/blob/main/docs/user/index.md")));
}

void WheelController::openLicences()
{
    // The packaged copy (Windows install dir, Linux share/, macOS Resources/), else the licence online.
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString &folder : {app, app + QStringLiteral("/../share/doc/arcade-wheel"), app + QStringLiteral("/../Resources/licenses")}) {
        const QFileInfo licence(folder + QStringLiteral("/LICENSE"));
        if (!licence.isFile()) continue;
#ifdef Q_OS_WIN
        QDesktopServices::openUrl(QUrl::fromLocalFile(licence.absoluteFilePath()));
#else
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(folder).absolutePath()));
#endif
        return;
    }
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/qa-p1/arcade-wheel/blob/main/LICENSE")));
}

QString WheelController::diagnostics() const
{
    auto header = ArcadeLink::DiagnosticsHeader::create(QStringLiteral("arcade.wheel"), QCoreApplication::applicationVersion(),
                                                        channel().isEmpty() ? QStringLiteral("not installed") : channel());
    header.linkEnabled = m_config.value(QStringLiteral("link")).toObject().value(QStringLiteral("enabled")).toBool(true);
    header.peersFrom(ArcadeLink::Locations::discover());
    QString text = header.render();
    text += QStringLiteral("Shortcut: %1 (%2)\n").arg(m_config.value(QStringLiteral("trigger")).toObject().value(QStringLiteral("shortcut")).toString(), m_triggerStatus.isEmpty() ? QStringLiteral("unknown") : m_triggerStatus);
    text += QStringLiteral("Decks: %1\n").arg(deckCount());
    text += QStringLiteral("Platform: %1\n").arg(QGuiApplication::platformName());
    return text;
}

void WheelController::copyDiagnostics()
{
    QGuiApplication::clipboard()->setText(diagnostics());
}
