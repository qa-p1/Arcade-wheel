#include "core/IconImageProvider.h"

#include <QFileInfo>
#include <QHash>
#include <QIcon>
#include <QPainter>
#include <QSvgRenderer>
#include <QUrl>

namespace {
// Crisp 24x24 monochrome fallback icons for built-in actions on platforms
// without an XDG icon theme (such as Windows).
QByteArray builtinSvg(const QString &name)
{
    static const QHash<QString, const char *> shapes{
        {QStringLiteral("utilities-terminal"),
         R"(<polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/>)"},
        {QStringLiteral("internet-web-browser"),
         R"(<circle cx="12" cy="12" r="9"/><path d="M3.6 9h16.8M3.6 15h16.8"/><path d="M12 3a13.5 13.5 0 0 1 0 18 13.5 13.5 0 0 1 0-18"/>)"},
        {QStringLiteral("folder"),
         R"(<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>)"},
        {QStringLiteral("system-lock-screen"),
         R"(<rect x="5" y="11" width="14" height="10" rx="2"/><path d="M8 11V7a4 4 0 0 1 8 0v4"/>)"},
        {QStringLiteral("system-suspend"),
         R"(<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>)"},
        {QStringLiteral("system-suspend-hibernate"),
         R"(<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/><line x1="15" y1="6" x2="20" y2="6"/><line x1="17" y1="9" x2="20" y2="9"/>)"},
        {QStringLiteral("system-log-out"),
         R"(<path d="M9 21H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h4"/><polyline points="16 17 21 12 16 7"/><line x1="21" y1="12" x2="9" y2="12"/>)"},
        {QStringLiteral("system-reboot"),
         R"(<path d="M21 12a9 9 0 1 1-2.64-6.36"/><polyline points="21 3 21 9 15 9"/>)"},
        {QStringLiteral("system-shutdown"),
         R"(<path d="M18.36 6.64a9 9 0 1 1-12.73 0"/><line x1="12" y1="2" x2="12" y2="12"/>)"},
        {QStringLiteral("camera-photo"),
         R"(<path d="M23 19a2 2 0 0 1-2 2H3a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h4l2-3h6l2 3h4a2 2 0 0 1 2 2z"/><circle cx="12" cy="13" r="4"/>)"},
        {QStringLiteral("media-playback-start"),
         R"(<polygon points="6 4 20 12 6 20 6 4"/>)"},
        {QStringLiteral("media-skip-forward"),
         R"(<polygon points="5 4 15 12 5 20 5 4"/><line x1="19" y1="5" x2="19" y2="19"/>)"},
        {QStringLiteral("media-skip-backward"),
         R"(<polygon points="19 20 9 12 19 4 19 20"/><line x1="5" y1="19" x2="5" y2="5"/>)"},
        {QStringLiteral("media-playback-stop"),
         R"(<rect x="6" y="6" width="12" height="12" rx="1.5"/>)"},
        {QStringLiteral("audio-volume-high"),
         R"(<polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><path d="M15.5 8.5a5 5 0 0 1 0 7"/><path d="M19 5a10 10 0 0 1 0 14"/>)"},
        {QStringLiteral("audio-volume-low"),
         R"(<polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><path d="M15.5 8.5a5 5 0 0 1 0 7"/>)"},
        {QStringLiteral("audio-volume-muted"),
         R"(<polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5"/><line x1="22" y1="9" x2="16" y2="15"/><line x1="16" y1="9" x2="22" y2="15"/>)"},
        {QStringLiteral("applications-other"),
         R"(<rect x="3" y="3" width="7" height="7" rx="1.5"/><rect x="14" y="3" width="7" height="7" rx="1.5"/><rect x="14" y="14" width="7" height="7" rx="1.5"/><rect x="3" y="14" width="7" height="7" rx="1.5"/>)"},
        {QStringLiteral("application-x-executable"),
         R"(<rect x="3" y="4" width="18" height="16" rx="2"/><line x1="3" y1="9" x2="21" y2="9"/><circle cx="7" cy="6.5" r="0.6"/><circle cx="10" cy="6.5" r="0.6"/>)"},
        {QStringLiteral("view-fullscreen"),
         R"(<polyline points="15 3 21 3 21 9"/><polyline points="9 21 3 21 3 15"/><line x1="21" y1="3" x2="14" y2="10"/><line x1="3" y1="21" x2="10" y2="14"/>)"},
        {QStringLiteral("window-restore"),
         R"(<rect x="4" y="8" width="12" height="12" rx="1.5"/><path d="M8 8V6a2 2 0 0 1 2-2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2h-2"/>)"},
        {QStringLiteral("window-pin"),
         R"(<line x1="12" y1="17" x2="12" y2="22"/><path d="M5 17h14v-1.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V6h1a2 2 0 0 0 0-4H8a2 2 0 0 0 0 4h1v4.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24Z"/>)"},
        {QStringLiteral("zoom-fit-best"),
         R"(<rect x="7" y="7" width="10" height="10" rx="1.5"/><path d="M3 8V5a2 2 0 0 1 2-2h3M16 3h3a2 2 0 0 1 2 2v3M21 16v3a2 2 0 0 1-2 2h-3M8 21H5a2 2 0 0 1-2-2v-3"/>)"},
        {QStringLiteral("window-close"),
         R"(<line x1="18" y1="6" x2="6" y2="18"/><line x1="6" y1="6" x2="18" y2="18"/>)"},
        {QStringLiteral("go-previous"),
         R"(<line x1="19" y1="12" x2="5" y2="12"/><polyline points="12 19 5 12 12 5"/>)"},
        {QStringLiteral("go-next"),
         R"(<line x1="5" y1="12" x2="19" y2="12"/><polyline points="12 5 19 12 12 19"/>)"},
        {QStringLiteral("go-up"),
         R"(<line x1="12" y1="19" x2="12" y2="5"/><polyline points="5 12 12 5 19 12"/>)"},
        {QStringLiteral("go-down"),
         R"(<line x1="12" y1="5" x2="12" y2="19"/><polyline points="19 12 12 19 5 12"/>)"},
        {QStringLiteral("go-first"),
         R"(<polyline points="11 17 6 12 11 7"/><polyline points="18 17 13 12 18 7"/>)"},
        {QStringLiteral("go-last"),
         R"(<polyline points="13 17 18 12 13 7"/><polyline points="6 17 11 12 6 7"/>)"},
        {QStringLiteral("view-refresh"),
         R"(<path d="M21 12a9 9 0 1 1-2.64-6.36"/><polyline points="21 3 21 9 15 9"/>)"},
    };
    const auto it = shapes.constFind(name);
    if (it == shapes.cend()) return {};
    return QByteArrayLiteral(
               R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#7C8596" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">)") +
           it.value() + QByteArrayLiteral("</svg>");
}
} // namespace

IconImageProvider::IconImageProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}

QImage IconImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    const int width = qBound(16, requestedSize.width() > 0 ? requestedSize.width() : 96, 256);
    const int height = qBound(16, requestedSize.height() > 0 ? requestedSize.height() : width, 256);
    // QML adds "?v=<generation>" after the encoded name to bypass its cache.
    QString name = QUrl::fromPercentEncoding(id.section(u'?', 0, 0).toUtf8());
    if (name.startsWith(QStringLiteral("qrc:/"))) name = name.mid(3);
    const bool fileExists = QFileInfo::exists(name);
    // Load raster icon files directly so they scale cleanly to the requested size
    // (QIcon::paint does not upscale a 48/64 px pixmap into a 96 px slot).
    if (fileExists && !name.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive)) {
        QImage loaded(name);
        if (!loaded.isNull()) {
            const QImage scaled = loaded.scaled(width, height, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QImage image(QSize(width, height), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage((width - scaled.width()) / 2, (height - scaled.height()) / 2, scaled);
            if (size) *size = image.size();
            return image;
        }
    }
    QIcon icon = fileExists ? QIcon(name) : QIcon::fromTheme(name);
    // Current Adwaita ships only symbolic action icons (media-playback-start-symbolic).
    bool symbolic = false;
    if (icon.isNull() && !QFileInfo::exists(name)) {
        icon = QIcon::fromTheme(name + QStringLiteral("-symbolic"));
        if (icon.isNull()) {
            // Names Adwaita has under another standard name only.
            static const QHash<QString, QString> aliases{
                {QStringLiteral("internet-web-browser"), QStringLiteral("web-browser-symbolic")},
                {QStringLiteral("system-suspend"), QStringLiteral("weather-clear-night-symbolic")},
                {QStringLiteral("system-suspend-hibernate"), QStringLiteral("weather-clear-night-symbolic")},
                {QStringLiteral("window-pin"), QStringLiteral("view-pin-symbolic")},
                {QStringLiteral("applications-other"), QStringLiteral("view-app-grid-symbolic")}};
            if (const auto alias = aliases.constFind(name); alias != aliases.cend()) icon = QIcon::fromTheme(*alias);
        }
        symbolic = !icon.isNull();
    }
    const QByteArray fallbackSvg = icon.isNull() ? builtinSvg(name) : QByteArray();
    if (icon.isNull() && fallbackSvg.isEmpty()) icon = QIcon::fromTheme(QStringLiteral("application-x-executable"));
    QImage image(QSize(width, height), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!fallbackSvg.isEmpty()) {
        QSvgRenderer renderer(fallbackSvg);
        const qreal inset = qMin(width, height) * 0.12;
        renderer.render(&painter, QRectF(inset, inset, width - inset * 2.0, height - inset * 2.0));
    } else if (icon.isNull()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(QStringLiteral("#64748b")));
        painter.drawRoundedRect(QRectF(5, 5, width - 10, height - 10), width * .22, height * .22);
        painter.setPen(QColor(QStringLiteral("#f8fafc")));
        QFont font = painter.font();
        font.setPixelSize(qMin(width, height) * .46);
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        painter.drawText(image.rect(), Qt::AlignCenter, QStringLiteral("A"));
    } else {
        icon.paint(&painter, image.rect(), Qt::AlignCenter, QIcon::Normal, QIcon::On);
    }
    if (name.startsWith(QStringLiteral(":/assets/arcade/"))) {
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(image.rect(), QColor(QStringLiteral("#E7EAF0")));
    } else if (symbolic) {
        // A mid grey that reads on the light and the dark cards.
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(image.rect(), QColor(QStringLiteral("#7C8596")));
    }
    if (size) *size = image.size();
    return image;
}
