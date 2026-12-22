#include "actions/ActionDispatcher.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

namespace {
// "~" and "~/…" mean the home folder, as people type them; no shell runs here to expand them.
QString expandHome(const QString &path)
{
    if (path == QLatin1String("~")) return QDir::homePath();
    return path.startsWith(QLatin1String("~/")) ? QDir::homePath() + path.mid(1) : path;
}

QStringList commandParts(const QString &command)
{
    auto parts = QProcess::splitCommand(command);
    for (QString &part : parts) part = expandHome(part);
    return parts;
}
} // namespace

ActionDispatcher::ActionDispatcher(PlatformBackend *backend) : m_backend(backend)
{
    auto link = std::make_unique<ArcadeLinkProvider>();
    m_arcade = link.get();
    registerProvider(std::move(link));
}

void ActionDispatcher::registerProvider(std::unique_ptr<ActionProvider> provider)
{
    if (provider) m_providers.push_back(std::move(provider));
}

ActionProvider *ActionDispatcher::provider(const QString &id) const
{
    for (const auto &candidate : m_providers)
        if (candidate->id() == id) return candidate.get();
    return nullptr;
}

void ActionDispatcher::setApplications(QVector<DiscoveredApplication> applications)
{
    m_applications = std::move(applications);
}

QString ActionDispatcher::unavailableReason(const QJsonObject &action) const
{
    const auto type = action.value(QStringLiteral("type")).toString();
    const auto payload = action.value(QStringLiteral("payload")).toObject();
    if (type == QStringLiteral("none")) return QStringLiteral("Choose an action");
    if (type == QStringLiteral("application")) {
        const auto id = payload.value(QStringLiteral("desktopId")).toString();
        for (const auto &app : m_applications)
            if (app.id == id) return {};
        return QStringLiteral("Application is not installed");
    }
    if (type == QStringLiteral("command")) {
        const auto parts = commandParts(payload.value(QStringLiteral("command")).toString());
        if (parts.isEmpty()) return QStringLiteral("Command is empty");
        if (QStandardPaths::findExecutable(parts.first()).isEmpty()) return QStringLiteral("Executable is unavailable");
        return {};
    }
    if (type == QStringLiteral("url"))
        return payload.value(QStringLiteral("url")).toString().isEmpty() ? QStringLiteral("URL is empty") : QString();
    if (type == QStringLiteral("file"))
        return QFileInfo::exists(expandHome(payload.value(QStringLiteral("path")).toString())) ? QString() : QStringLiteral("File or folder is missing");
    if (type == QStringLiteral("desktop")) {
        if (m_backend && !m_backend->supportsDesktopActions())
            return QStringLiteral("Desktop actions are not supported on this platform");
        return payload.value(QStringLiteral("id")).toString().isEmpty() ? QStringLiteral("Action is incomplete") : QString();
    }
    if (type == QStringLiteral("system") || type == QStringLiteral("media"))
        return payload.value(QStringLiteral("id")).toString().isEmpty() ? QStringLiteral("Action is incomplete") : QString();
    if (type == QStringLiteral("arcade")) return m_arcade->unavailableReason(action);
    if (type == QStringLiteral("plugin")) {
        const auto id = payload.value(QStringLiteral("providerId")).toString();
        const auto *resolved = provider(id);
        if (!resolved) return QStringLiteral("Provider is unavailable");
        if (!resolved->available()) return resolved->unavailableReason();
        if (payload.value(QStringLiteral("toolId")).toString().isEmpty()) return QStringLiteral("Choose a provider tool");
        return {};
    }
    return QStringLiteral("Unknown action type");
}

bool ActionDispatcher::execute(const QJsonObject &action, bool focusExisting, QString *error)
{
    const auto unavailable = unavailableReason(action);
    if (!unavailable.isEmpty()) {
        if (error) *error = unavailable;
        return false;
    }
    const auto type = action.value(QStringLiteral("type")).toString();
    const auto payload = action.value(QStringLiteral("payload")).toObject();
    if (type == QStringLiteral("application"))
        return m_backend->launchApplication(payload.value(QStringLiteral("desktopId")).toString(), focusExisting, error);
    if (type == QStringLiteral("command")) {
        auto parts = commandParts(payload.value(QStringLiteral("command")).toString());
        const auto program = parts.takeFirst();
        const auto workingDirectory = expandHome(payload.value(QStringLiteral("workingDirectory")).toString());
        if (!QProcess::startDetached(program, parts, workingDirectory)) {
            if (error) *error = QStringLiteral("Couldn't start %1").arg(program);
            return false;
        }
        return true;
    }
    if (type == QStringLiteral("url")) {
        const auto url = QUrl::fromUserInput(payload.value(QStringLiteral("url")).toString());
        if (QDesktopServices::openUrl(url)) return true;
        if (error) *error = QStringLiteral("Couldn't open URL");
        return false;
    }
    if (type == QStringLiteral("file")) {
        const auto url = QUrl::fromLocalFile(expandHome(payload.value(QStringLiteral("path")).toString()));
        if (QDesktopServices::openUrl(url)) return true;
        if (error) *error = QStringLiteral("Couldn't open file or folder");
        return false;
    }
    if (type == QStringLiteral("system"))
        return m_backend->performSystemAction(payload.value(QStringLiteral("id")).toString(), error);
    if (type == QStringLiteral("media"))
        return m_backend->performSystemAction(QStringLiteral("media:") + payload.value(QStringLiteral("id")).toString(), error);
    if (type == QStringLiteral("desktop"))
        return m_backend->performSystemAction(QStringLiteral("desktop:") + payload.value(QStringLiteral("id")).toString(), error);
    if (type == QStringLiteral("arcade")) return m_arcade->execute(action, error);
    if (type == QStringLiteral("plugin")) {
        const auto id = payload.value(QStringLiteral("providerId")).toString();
        return provider(id)->execute(action, error);
    }
    if (error) *error = QStringLiteral("Provider is unavailable");
    return false;
}
