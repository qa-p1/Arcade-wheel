#include "link/AppMetadata.h"
#include "link/WheelLink.h"
#include "core/FirstFrame.h"
#include "providers/ArcadeLinkProvider.h"
#include "core/WheelPaths.h"

#include "core/WheelController.h"

#include <QFileInfo>
#include <QHash>
#include "link/qt/ArcadeAccelerator.h"
#include "install/AppInstaller.h"
#include <QDir>
#include <QStandardPaths>
#include <QThread>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>
#include <QUrl>

using namespace ArcadeLink;

struct WheelLink::PresenceState {
    std::unique_ptr<Server> server;
    QString tray = QStringLiteral("own");
};

namespace {
QString backendShortcut(QString accelerator)
{
#ifdef Q_OS_MACOS
    // Qt portable shortcuts swap Control/Meta to preserve Command semantics.
    auto parts = accelerator.split('+');
    for (auto &part : parts) {
        if (part == u"Ctrl") part = QStringLiteral("Meta");
        else if (part == u"Super") part = QStringLiteral("Ctrl");
    }
    accelerator = parts.join('+');
#else
    accelerator.replace(QStringLiteral("Super+"), QStringLiteral("Meta+"));
#endif
    const QHash<QString, QString> names{{"Slash", "/"}, {"Backslash", "\\"}, {"BracketLeft", "["}, {"BracketRight", "]"}, {"Quote", "'"}, {"Backquote", "`"}, {"Minus", "-"}, {"Equal", "="}, {"Semicolon", ";"}, {"Comma", ","}, {"Period", "."}, {"PageUp", "PgUp"}, {"PageDown", "PgDown"}};
    const QString key = accelerator.section('+', -1);
    if (names.contains(key)) accelerator = accelerator.left(accelerator.size() - key.size()) + names.value(key);
    return accelerator;
}
QString canonicalTrigger(QString shortcut)
{
#ifdef Q_OS_MACOS
    auto parts = shortcut.split('+');
    for (auto &part : parts) {
        if (part.compare("Ctrl", Qt::CaseInsensitive) == 0 || part.compare("Control", Qt::CaseInsensitive) == 0) part = QStringLiteral("Super");
        else if (part.compare("Meta", Qt::CaseInsensitive) == 0) part = QStringLiteral("Ctrl");
    }
    shortcut = parts.join('+');
#endif
    return Accelerator::normalize(shortcut);
}

} // namespace

WheelLink::WheelLink(QString version, QObject *parent, bool background)
    : QObject(parent), m_version(std::move(version)), m_startMode(background ? "background" : "foreground"),
      m_locations(Locations::discover()), m_presence(std::make_shared<PresenceState>())
{
}

WheelLink::~WheelLink()
{
    stop();
    if (m_ioWorker && m_ioWorker->thread()->isRunning())
        QMetaObject::invokeMethod(m_ioWorker, [] {}, Qt::BlockingQueuedConnection);
}

QJsonArray WheelLink::actions()
{
    const QJsonArray all{QStringLiteral("linux"), QStringLiteral("windows"), QStringLiteral("macos")};
    return {
        QJsonObject{{QStringLiteral("id"), QStringLiteral("wheel.add_action")}, {QStringLiteral("version"), 1}, {QStringLiteral("title"), QStringLiteral("Add to Wheel")}, {QStringLiteral("verb"), QStringLiteral("add")}, {QStringLiteral("accepts"), QJsonArray{QStringLiteral("text/url"), QStringLiteral("text/plain;hint=command"), QStringLiteral("file/*"), QStringLiteral("folder/reference"), QStringLiteral("structured/arcade-action")}}, {QStringLiteral("produces"), QJsonArray{}}, {QStringLiteral("effects"), QJsonArray{QStringLiteral("persists"), QStringLiteral("opens-ui")}}, {QStringLiteral("interactive"), true}, {QStringLiteral("privacy"), QStringLiteral("local")}, {QStringLiteral("platforms"), all}, {QStringLiteral("available"), true},
                    // Link 1.1: files, folders and pages from the menus, and any app's action (an offer); never on
                    // every image or video in the browser. Listed after what the selection is for.
                    {QStringLiteral("surfaces"), QJsonArray{QStringLiteral("file-menu"), QStringLiteral("folder-menu"), QStringLiteral("browser-link"), QStringLiteral("browser-page"), QStringLiteral("palette")}},
                    {QStringLiteral("rank"), QJsonObject{{QStringLiteral("*"), 10}}},
                    {QStringLiteral("keywords"), QJsonArray{QStringLiteral("pin"), QStringLiteral("shortcut"), QStringLiteral("favorite")}}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("wheel.show")}, {QStringLiteral("version"), 1}, {QStringLiteral("title"), QStringLiteral("Show the Wheel")}, {QStringLiteral("verb"), QStringLiteral("show")}, {QStringLiteral("accepts"), QJsonArray{}}, {QStringLiteral("produces"), QJsonArray{}}, {QStringLiteral("effects"), QJsonArray{QStringLiteral("opens-ui")}}, {QStringLiteral("interactive"), true}, {QStringLiteral("privacy"), QStringLiteral("local")}, {QStringLiteral("platforms"), all}, {QStringLiteral("available"), true}, {QStringLiteral("surfaces"), QJsonArray{QStringLiteral("palette")}}},
    };
}

QJsonArray WheelLink::menuItems()
{
    return {QJsonObject{{QStringLiteral("id"), QStringLiteral("show-wheel")},
                        {QStringLiteral("title"), QStringLiteral("Open wheel")},
                        {QStringLiteral("kind"), QStringLiteral("action")},
                        {QStringLiteral("enabled"), true},
                        {QStringLiteral("effects"), QJsonArray{QStringLiteral("opens-ui")}}}};
}

QVariantMap WheelLink::draftFor(const QJsonObject &content, QString *error)
{
    const QString type = content.value(QStringLiteral("type")).toString();
    const QString text = content.value(QStringLiteral("text")).toString().trimmed();
    const QString path = content.value(QStringLiteral("path")).toString();
    if (type == u"structured/arcade-action") {
        const auto data = content.value(QStringLiteral("data")).toObject();
        const auto app = data.value(QStringLiteral("app")).toString();
        const auto action = data.value(QStringLiteral("action")).toString();
        const auto input = data.value(QStringLiteral("input")).toString(QStringLiteral("none"));
        const QStringList inputs{QStringLiteral("none"), QStringLiteral("clipboard"), QStringLiteral("lens-selection"), QStringLiteral("file-selection")};
        // Any Arcade app's action (an offer from Link's shared list names no version: 1), not only the apps this
        // build knows; whether that app is installed is shown on the slot, as for every Arcade slot.
        static const QRegularExpression arcadeId(QStringLiteral("^arcade\\.[a-z][a-z0-9-]*$"));
        if (!arcadeId.match(app).hasMatch() || app == Ids::Wheel || action.isEmpty() || data.value(QStringLiteral("version")).toInt(1) < 1 || data.value(QStringLiteral("title")).toString().isEmpty() || !inputs.contains(input) || (data.contains(QStringLiteral("options")) && !data.value(QStringLiteral("options")).isObject())) {
            if (error) *error = QStringLiteral("The Arcade action reference is incomplete or invalid");
            return {};
        }
        QJsonObject payload{{QStringLiteral("app"), app}, {QStringLiteral("action"), action}, {QStringLiteral("version"), data.value(QStringLiteral("version")).toInt(1)}, {QStringLiteral("input"), input}, {QStringLiteral("options"), data.value(QStringLiteral("options")).toObject()}};
        if (data.contains(QStringLiteral("preset"))) payload.insert(QStringLiteral("preset"), data.value(QStringLiteral("preset")));
        return {{QStringLiteral("type"), QStringLiteral("arcade")}, {QStringLiteral("name"), data.value(QStringLiteral("title")).toString()}, {QStringLiteral("icon"), glyphFor(app)}, {QStringLiteral("payload"), payload.toVariantMap()}};
    }
    if (typeMatches(QStringLiteral("text/url"), type)) {
        const QUrl url = QUrl::fromUserInput(text);
        if (!url.isValid() || text.isEmpty()) {
            if (error) *error = QStringLiteral("The URL is empty or invalid");
            return {};
        }
        return {{QStringLiteral("type"), QStringLiteral("url")},
                {QStringLiteral("name"), url.host().isEmpty() ? QStringLiteral("Website") : url.host()},
                {QStringLiteral("icon"), QStringLiteral("internet-web-browser")},
                {QStringLiteral("payload"), QVariantMap{{QStringLiteral("url"), text}}}};
    }
    if (contentMatches(QStringLiteral("text/plain;hint=command"), content)) {
        // Wheel runs commands directly, never through a shell; the picker says so.
        const QStringList parts = QProcess::splitCommand(text);
        if (parts.isEmpty()) {
            if (error) *error = QStringLiteral("The command is empty");
            return {};
        }
        return {{QStringLiteral("type"), QStringLiteral("command")},
                {QStringLiteral("name"), QFileInfo(parts.first()).fileName()},
                {QStringLiteral("icon"), QStringLiteral("utilities-terminal")},
                {QStringLiteral("payload"), QVariantMap{{QStringLiteral("command"), text}}}};
    }
    if (type.startsWith(QStringLiteral("file/")) || type == u"folder/reference") {
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            if (error) *error = QStringLiteral("The file or folder doesn't exist");
            return {};
        }
        return {{QStringLiteral("type"), QStringLiteral("file")},
                {QStringLiteral("name"), QFileInfo(path).fileName()},
                {QStringLiteral("icon"), QStringLiteral("folder")},
                {QStringLiteral("payload"), QVariantMap{{QStringLiteral("path"), path}}}};
    }
    if (error) *error = QStringLiteral("Arcade Wheel can't make an action from %1").arg(type);
    return {};
}

void WheelLink::setController(WheelController *controller)
{
    m_controller = controller;
    m_ioWorker = controller->arcadeWorker();
    const auto updateBusy = [this] {
        bool busy = m_controller && m_controller->linkPending();
        if (m_controller)
            for (const auto &value : m_controller->linkJobs()) {
                busy |= value.toMap().value(QStringLiteral("running")).toBool();
            }
        m_busy.store(busy);
    };
    // Link 1.4: tell app.event subscribers (Tools' tour) on the I/O worker, which owns the server.
    connect(controller, &WheelController::shortcutUsed, this, [this] {
        const auto state = m_presence;
        if (m_ioWorker)
            QMetaObject::invokeMethod(m_ioWorker, [state] {
                if (state->server) state->server->publishShortcutUsed(QStringLiteral("trigger"));
            });
    });
    connect(controller, &WheelController::linkJobsChanged, this, updateBusy);
    connect(controller, &WheelController::linkDraftChanged, this, updateBusy);
    m_addCancelTimer.setInterval(100);
    connect(&m_addCancelTimer, &QTimer::timeout, this, [this] {
        if (m_pendingAdd && m_pendingAdd->cancelled() && m_controller) m_controller->finishLinkAction(false);
    });
    connect(controller, &WheelController::linkActionFinished, this, [this](bool saved, const QString &where) {
        if (!m_pendingAdd) return;
        const Responder r = *m_pendingAdd;
        m_pendingAdd.reset();
        m_addCancelTimer.stop();
        if (saved)
            respond(r, [where](const Responder &reply) { reply.finish({{QStringLiteral("message"), where.isEmpty() ? QStringLiteral("Added to the Wheel") : QStringLiteral("Added to %1").arg(where)}}); });
        else
            respond(r, [](const Responder &reply) { reply.finishError(Error::make(QStringLiteral("denied"), QStringLiteral("cancelled in Arcade Wheel"), QStringLiteral("user_cancelled"))); });
    });
}

void WheelLink::invoke(const QJsonObject &request, const Responder &responder, const QVariantMap &draft, const QString &draftError)
{
    if (m_controller && !m_controller->config().value("link").toMap().value("enabled", true).toBool()) {
        respond(responder, [](const Responder &r) { r.fail(Error::make("denied", {}, "disabled")); });
        return;
    }
    if (request.value("version").toInt(1) != 1) {
        respond(responder, [](const Responder &r) { r.fail(Error::make("version_mismatch", {})); });
        return;
    }
    const QString action = request.value(QStringLiteral("action")).toString();
    if (!m_controller) {
        respond(responder, [](const Responder &r) { r.fail(Error::make(QStringLiteral("not_running"), QStringLiteral("Arcade Wheel isn't ready"))); });
        return;
    }
    if (action == u"wheel.show") {
        m_controller->showWheel();
        respond(responder, [](const Responder &r) { r.done({{QStringLiteral("message"), QStringLiteral("The Wheel is open")}}); });
        return;
    }
    if (action != u"wheel.add_action") {
        respond(responder, [action](const Responder &r) { r.fail(Error::make(QStringLiteral("unavailable"), QStringLiteral("no such action"), QStringLiteral("Arcade Wheel has no action %1").arg(action))); });
        return;
    }
    const QJsonArray inputs = request.value(QStringLiteral("inputs")).toArray();
    if (inputs.isEmpty()) {
        respond(responder, [](const Responder &r) { r.fail(Error::make(QStringLiteral("unsupported_input"), QStringLiteral("nothing to add"))); });
        return;
    }
    const auto error = draftError;
    if (draft.isEmpty()) {
        respond(responder, [error](const Responder &r) { r.fail(Error::make(QStringLiteral("unsupported_input"), error)); });
        return;
    }
    const QJsonObject context = request.value(QStringLiteral("context")).toObject();
    const QString source = m_controller->peerDisplayName(context.value(QStringLiteral("source")).toString(responder.peerId()));
    // Nothing is saved until the user picks a slot and confirms in Settings.
    if (!m_controller->beginLinkAction(draft, source)) {
        respond(responder, [](const Responder &r) { r.fail(Error::make(QStringLiteral("busy"), QStringLiteral("another action is waiting to be placed"))); });
        return;
    }
    respond(responder, [](const Responder &r) { r.startJob(); });
    m_pendingAdd = responder;
    m_addCancelTimer.start();
}

QJsonObject WheelLink::manifest(const QJsonObject &config, const QString &version)
{
    const QJsonObject link = config.value(QStringLiteral("link")).toObject();
    const bool enabled = link.value(QStringLiteral("enabled")).toBool(true);
    QJsonArray shortcuts;
    const QString trigger = config.value(QStringLiteral("trigger")).toObject().value(QStringLiteral("shortcut")).toString();
    const QString accelerator = canonicalTrigger(trigger);
    // SPEC 8.5: a cleared trigger stays listed with an empty accelerator (a mouse trigger has no chord to list).
    if (!accelerator.isEmpty() || trigger.trimmed().isEmpty())
        shortcuts.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("trigger")}, {QStringLiteral("accelerator"), accelerator}});
    QJsonArray protocol;
    for (int p : supportedProtocols()) protocol.append(p);
    return {{QStringLiteral("schema"), 1},
            {QStringLiteral("id"), Ids::Wheel},
            {QStringLiteral("name"), AppMetadata::appName(Ids::Wheel)},
            {QStringLiteral("version"), version},
            {QStringLiteral("link"), QJsonObject{{QStringLiteral("protocol"), protocol}}},
            {QStringLiteral("executable"), executablePath()},
            {QStringLiteral("launch"), QJsonObject{{QStringLiteral("background"), QJsonArray{QStringLiteral("--background")}}}},
            {QStringLiteral("shortcuts"), shortcuts},
            {QStringLiteral("events"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("shortcut.used")},
                                                              {QStringLiteral("title"), AppMetadata::appName(Ids::Wheel) + QStringLiteral(" shortcut pressed")}}}},
            {QStringLiteral("menu"), menuItems()},
            {QStringLiteral("logs"), WheelPaths::logsDir()},
            {QStringLiteral("install"), AppInstaller::installMethod()},
            {QStringLiteral("docs"), QJsonObject{{QStringLiteral("version"), version}}},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("linkEnabled"), enabled}}},
            {QStringLiteral("actions"), enabled ? actions() : QJsonArray()}};
}

void WheelLink::respond(const Responder &r, std::function<void(const Responder &)> reply)
{
    if (m_ioWorker) QMetaObject::invokeMethod(m_ioWorker, [r, reply = std::move(reply)] { reply(r); });
}

void WheelLink::apply(const QJsonObject &next)
{
    if (!m_ioWorker) return;
    const auto configSnapshot = next;
    const auto state = m_presence;
    const auto loc = m_locations;
    const auto version = m_version;
    const auto startMode = m_startMode;
    QMetaObject::invokeMethod(m_ioWorker, [this, state, loc, version, configSnapshot, startMode] {
        const auto manifest = WheelLink::manifest(configSnapshot, version);
        QString startError;
        const bool changed = writeManifest(loc, manifest, &startError);
        const bool enabled = manifest.value("settings").toObject().value("linkEnabled").toBool();
        if (enabled && !state->server) {
            state->server = std::make_unique<Server>(Ids::Wheel, version, loc);
            state->server->describe = [] { return WheelLink::actions(); };
            state->server->status = [startMode] {
                return QJsonObject{{"mode", startMode}, {"firstFrameMs", FirstFrame::json()}};
            };
            state->server->trayState = [state] { return state->tray; };
            state->server->settings = [this](const QJsonObject &, const Responder &r) {
                QMetaObject::invokeMethod(this, [this, r] {
                    if (!m_controller) {
                        respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                        return;
                    }
                    m_controller->requestSettings();
                    respond(r, [](const Responder &reply) { reply.done({{"opened", true}}); });
                });
            };
            state->server->restartReady = [this](const QString &requested) {
                return m_busy.load() && requested != u"force" ? Error::make("busy", "Wheel has an active job or an action waiting to be saved.") : Error{};
            };
            state->server->restart = [this](const QString &) {
                QMetaObject::invokeMethod(this, [this] { if (m_controller) m_controller->requestRestart(); });
            };
            state->server->menu = [](const QJsonObject &, const Responder &r) { r.done({{"items", menuItems()}}); };
            state->server->menuInvoke = [this](const QJsonObject &params, const Responder &r) {
                if (params.value("id").toString() != u"show-wheel") {
                    r.fail(Error::make("unavailable", "No such menu item."));
                    return;
                }
                QMetaObject::invokeMethod(this, [this, r] {
                    if (!m_controller) {
                        respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                        return;
                    }
                    m_controller->showWheel();
                    respond(r, [](const Responder &reply) { reply.done({{"done", true}}); });
                });
            };
            state->server->shortcutsSet = [this](const QJsonObject &params, const Responder &r) {
                QString error;
                const QString accelerator = Accelerator::normalize(params.value("accelerator").toString(), &error);
                if (params.value("id").toString() != u"trigger") {
                    r.fail(Error::make("unavailable", "No such global shortcut."));
                    return;
                }
                if (params.value("accelerator").toString().trimmed().isEmpty()) {
                    // Link 1.4 (SPEC 8.5): another app took the chord; let it go and keep "none".
                    QMetaObject::invokeMethod(this, [this, r] {
                        if (!m_controller) {
                            respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                            return;
                        }
                        const bool cleared = m_controller->clearShortcut();
                        respond(r, [cleared](const Responder &reply) {
                            if (cleared) reply.done(QJsonObject{{"applied", true}, {"via", "native"}});
                            else reply.fail(Error::make("internal", QStringLiteral("Couldn't save the trigger.")));
                        });
                    });
                    return;
                }
                if (accelerator.isEmpty() || accelerator.contains(' ')) {
                    r.fail(Error::make("denied", error.isEmpty() ? QStringLiteral("Use one keyboard chord for the hold trigger.") : error));
                    return;
                }
                QMetaObject::invokeMethod(this, [this, r, accelerator] {
                    if (!m_controller) {
                        respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                        return;
                    }
                    if (!m_controller->applyShortcut(backendShortcut(accelerator))) {
                        const auto message = m_controller->shortcutConflict().isEmpty() ? m_controller->lastError() : m_controller->shortcutConflict();
                        const auto code = m_controller->shortcutFailureCode();
                        respond(r, [message, code](const Responder &reply) { reply.fail(Error::make(code, message)); });
                        return;
                    }
                    const auto result = m_controller->shortcutRegistration();
                    respond(r, [result](const Responder &reply) { reply.done(result); });
                });
            };
            state->server->settingsExport = [this, loc](const QJsonObject &, const Responder &r) {
                QMetaObject::invokeMethod(this, [this, loc, r] {
                    if (!m_controller) {
                        respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                        return;
                    }
                    const auto config = QJsonObject::fromVariantMap(m_controller->config());
                    respond(r, [config, loc](const Responder &reply) {
                        QString error;
                        const QString path = QDir(loc.handoff).filePath(QStringLiteral("wheel-settings-%1.json").arg(ConfigStore::freshId()));
                        if (!ensurePrivateDir(loc.handoff) || !ConfigStore().exportTo(config, path, &error)) {
                            reply.fail(Error::make("io", error));
                            return;
                        }
                        reply.done({{"outputs", QJsonArray{QJsonObject{{"type", "file/any"}, {"path", path}}}}});
                    });
                });
            };
            state->server->settingsImport = [this](const QJsonObject &params, const Responder &r) {
                const auto inputs = params.value("inputs").toArray();
                if (inputs.size() != 1 || !inputs.first().toObject().value("type").toString().startsWith("file/") || !QDir::isAbsolutePath(inputs.first().toObject().value("path").toString())) {
                    r.fail(Error::make("unsupported_input", "Supply one absolute settings file."));
                    return;
                }
                const QString path = inputs.first().toObject().value("path").toString();
                if (QFileInfo(path).size() > MaxLineBytes) {
                    r.fail(Error::make("too_large", "The settings file exceeds 1 MiB.", {}, MaxLineBytes));
                    return;
                }
                QMetaObject::invokeMethod(this, [this, r, path] {
                    if (!m_controller) {
                        respond(r, [](const Responder &reply) { reply.fail(Error::make("not_running", {})); });
                        return;
                    }
                    const bool ok = m_controller->importConfig(path);
                    const auto error = m_controller->lastError();
                    respond(r, [ok, error](const Responder &reply) {
                        if (ok) reply.done({{"imported", true}, {"restartRequired", false}});
                        else reply.fail(Error::make("denied", error));
                    });
                });
            };
            state->server->invoke = [this](const QJsonObject &request, const Responder &r) {
                QString error;
                QVariantMap draft;
                if (request.value("action").toString() == "wheel.add_action") {
                    const auto inputs = request.value("inputs").toArray();
                    if (!inputs.isEmpty()) draft = draftFor(inputs.first().toObject(), &error);
                }
                QMetaObject::invokeMethod(this, [this, request, r, draft, error] { invoke(request, r, draft, error); });
            };
            state->server->activate = [this] {
                QMetaObject::invokeMethod(this, [this] { if (m_controller) m_controller->requestSettings(); });
                return true;
            };
            state->server->quit = [this] {
                QMetaObject::invokeMethod(this, [this] { if (m_controller) m_controller->requestQuit(); });
                return true;
            };
            if (!state->server->start(&startError)) state->server.reset();
        } else if (!enabled) state->server.reset();
        else if (changed) state->server->notifyChanged();
        const bool live = state->server && state->server->listening();
        QMetaObject::invokeMethod(this, [this, live, startError] { m_listening.store(live); emit diagnosticsChanged(live ? QStringLiteral("Listening") : QStringLiteral("Not listening"), startError); });
    });
    if (!next.value("link").toObject().value("enabled").toBool(true) && m_controller)
        m_controller->finishLinkAction(false);
}

void WheelLink::stop()
{
    m_addCancelTimer.stop();
    m_listening.store(false);
    if (m_ioWorker) QMetaObject::invokeMethod(m_ioWorker, [state = m_presence] { state->server.reset(); });
}

bool WheelLink::listening() const { return m_listening.load(); }

void WheelLink::setTrayState(const QString &tray)
{
    if (m_ioWorker) QMetaObject::invokeMethod(m_ioWorker, [state = m_presence, tray] { state->tray = tray; });
}
