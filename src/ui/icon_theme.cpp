#include "ui/icon_theme.hpp"

#include <QByteArray>
#include <QHash>
#include <QPainter>
#include <QPixmap>
#include <QSvgRenderer>

namespace sshfm::ui {

namespace {

QByteArray svgWrap(const QString& color, const QString& body) {
    return QStringLiteral(
               "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" "
               "fill=\"none\" stroke=\"%1\" stroke-width=\"1.85\" "
               "stroke-linecap=\"round\" stroke-linejoin=\"round\">%2</svg>")
        .arg(color, body)
        .toUtf8();
}

QByteArray svgMarkupFor(const QString& name) {
    // ---- 工具栏 & 动作 ----
    if (name == QLatin1String("connect")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M12 22v-5\"/>"
            "<path d=\"M9 8V2\"/>"
            "<path d=\"M15 8V2\"/>"
            "<path d=\"M18 8v5a6 6 0 0 1-12 0V8Z\"/>"));
    }
    if (name == QLatin1String("stop")) {
        return svgWrap(QStringLiteral("#DC2626"), QStringLiteral(
            "<circle cx=\"12\" cy=\"12\" r=\"9\"/>"
            "<rect x=\"9\" y=\"9\" width=\"6\" height=\"6\" rx=\"1\" fill=\"#DC2626\"/>"));
    }
    if (name == QLatin1String("disconnect")) {
        return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
            "<path d=\"M12 2v10\"/>"
            "<path d=\"M18.4 6.6a9 9 0 1 1-12.77.04\"/>"));
    }
    if (name == QLatin1String("sidebar")) {
        return svgWrap(QStringLiteral("#334155"), QStringLiteral(
            "<rect x=\"3\" y=\"4\" width=\"18\" height=\"16\" rx=\"2.5\"/>"
            "<path d=\"M9 4v16\"/>"));
    }
    if (name == QLatin1String("go-up")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<path d=\"m5 12 7-7 7 7\"/>"
            "<path d=\"M12 19V5\"/>"));
    }
    if (name == QLatin1String("refresh")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<path d=\"M3 12a9 9 0 0 1 15-6.7L21 8\"/>"
            "<path d=\"M21 3v5h-5\"/>"
            "<path d=\"M21 12a9 9 0 0 1-15 6.7L3 16\"/>"
            "<path d=\"M8 16H3v5\"/>"));
    }
    if (name == QLatin1String("upload")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M12 15V3\"/>"
            "<path d=\"m7 8 5-5 5 5\"/>"
            "<path d=\"M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4\"/>"));
    }
    if (name == QLatin1String("download")) {
        return svgWrap(QStringLiteral("#059669"), QStringLiteral(
            "<path d=\"M12 3v12\"/>"
            "<path d=\"m7 10 5 5 5-5\"/>"
            "<path d=\"M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4\"/>"));
    }
    if (name == QLatin1String("download-as")) {
        return svgWrap(QStringLiteral("#0D9488"), QStringLiteral(
            "<path d=\"M4 20h16a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z\"/>"
            "<path d=\"M12 10v6\"/>"
            "<path d=\"m9 13 3 3 3-3\"/>"));
    }
    if (name == QLatin1String("save")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M19 21H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h11l5 5v11a2 2 0 0 1-2 2z\"/>"
            "<polyline points=\"17 21 17 13 7 13 7 21\"/>"
            "<polyline points=\"7 3 7 8 15 8\"/>"));
    }
    if (name == QLatin1String("terminal")) {
        return svgWrap(QStringLiteral("#0F172A"), QStringLiteral(
            "<rect x=\"2\" y=\"4\" width=\"20\" height=\"16\" rx=\"2.5\"/>"
            "<path d=\"m6 9 3 3-3 3\"/>"
            "<path d=\"M12 15h6\"/>"));
    }
    if (name == QLatin1String("zip")) {
        return svgWrap(QStringLiteral("#D97706"), QStringLiteral(
            "<path d=\"M21 8v11a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V8\"/>"
            "<rect x=\"2\" y=\"3\" width=\"20\" height=\"5\" rx=\"1\"/>"
            "<path d=\"M10 12h4\"/>"));
    }
    if (name == QLatin1String("extract")) {
        return svgWrap(QStringLiteral("#EA580C"), QStringLiteral(
            "<path d=\"M21 10v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-9\"/>"
            "<path d=\"M12 3v10\"/>"
            "<path d=\"m8 7 4-4 4 4\"/>"
            "<path d=\"M3 10h18\"/>"));
    }
    if (name == QLatin1String("settings")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<circle cx=\"12\" cy=\"12\" r=\"3\"/>"
            "<path d=\"M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09A1.65 1.65 0 0 0 9 19.4a1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33H9a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82V9c.26.6.77 1.02 1.51 1H21a2 2 0 1 1 0 4h-.09c-.74-.02-1.25.4-1.51 1Z\"/>"));
    }
    if (name == QLatin1String("plus")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M12 5v14\"/>"
            "<path d=\"M5 12h14\"/>"));
    }
    if (name == QLatin1String("search")) {
        return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
            "<circle cx=\"11\" cy=\"11\" r=\"7\"/>"
            "<path d=\"m20 20-3.5-3.5\"/>"));
    }
    if (name == QLatin1String("chevron-up")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<path d=\"m18 15-6-6-6 6\"/>"));
    }
    if (name == QLatin1String("sun")) {
        return svgWrap(QStringLiteral("#D97706"), QStringLiteral(
            "<circle cx=\"12\" cy=\"12\" r=\"4\"/>"
            "<path d=\"M12 2v2M12 20v2m-7.07-17.07 1.41 1.41m11.32 11.32 1.41 1.41M2 12h2m16 0h2m-17.07 7.07 1.41-1.41m11.32-11.32 1.41-1.41\"/>"));
    }
    if (name == QLatin1String("moon")) {
        return svgWrap(QStringLiteral("#4F46E5"), QStringLiteral(
            "<path d=\"M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z\"/>"));
    }
    if (name == QLatin1String("wrap")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<line x1=\"3\" y1=\"6\" x2=\"21\" y2=\"6\"/>"
            "<path d=\"M3 12h15a3 3 0 1 1 0 6h-4\"/>"
            "<polyline points=\"16 16 14 18 16 20\"/>"
            "<line x1=\"3\" y1=\"18\" x2=\"10\" y2=\"18\"/>"));
    }
    if (name == QLatin1String("chevron-down")) {
        return svgWrap(QStringLiteral("#475569"), QStringLiteral(
            "<path d=\"m6 9 6 6 6-6\"/>"));
    }
    if (name == QLatin1String("close")) {
        return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
            "<path d=\"M18 6 6 18\"/>"
            "<path d=\"m6 6 12 12\"/>"));
    }
    if (name == QLatin1String("collapse")) {
        return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
            "<path d=\"m11 17-5-5 5-5\"/>"
            "<path d=\"m18 17-5-5 5-5\"/>"));
    }
    if (name == QLatin1String("eye")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M2 12s3.5-7 10-7 10 7 10 7-3.5 7-10 7-10-7-10-7Z\"/>"
            "<circle cx=\"12\" cy=\"12\" r=\"3\"/>"));
    }
    if (name == QLatin1String("trash")) {
        return svgWrap(QStringLiteral("#DC2626"), QStringLiteral(
            "<path d=\"M3 6h18\"/>"
            "<path d=\"M8 6V4h8v2\"/>"
            "<path d=\"M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6\"/>"));
    }
    if (name == QLatin1String("folder-plus")) {
        return svgWrap(QStringLiteral("#D97706"), QStringLiteral(
            "<path d=\"M4 20h16a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z\"/>"
            "<path d=\"M12 10v6\"/>"
            "<path d=\"M9 13h6\"/>"));
    }

    // ---- 侧栏站点图标 ----
    if (name == QLatin1String("server")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<rect x=\"3\" y=\"3\" width=\"18\" height=\"7\" rx=\"1.5\"/>"
            "<rect x=\"3\" y=\"14\" width=\"18\" height=\"7\" rx=\"1.5\"/>"
            "<circle cx=\"7\" cy=\"6.5\" r=\".6\" fill=\"#2563EB\"/>"
            "<circle cx=\"7\" cy=\"17.5\" r=\".6\" fill=\"#2563EB\"/>"));
    }
    if (name == QLatin1String("ssh-host")) {
        return svgWrap(QStringLiteral("#0D9488"), QStringLiteral(
            "<rect x=\"2\" y=\"4\" width=\"20\" height=\"16\" rx=\"2\"/>"
            "<path d=\"m6 10 3 2.5L6 15\"/>"
            "<path d=\"M11 15h6\"/>"));
    }
    if (name == QLatin1String("bookmark")) {
        return svgWrap(QStringLiteral("#D97706"), QStringLiteral(
            "<path d=\"m19 21-7-5-7 5V5a2 2 0 0 1 2-2h10a2 2 0 0 1 2 2Z\" fill=\"#FEF3C7\"/>"));
    }
    if (name == QLatin1String("folder-group")) {
        return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
            "<path d=\"M4 20h16a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z\" fill=\"#F1F5F9\"/>"));
    }

    // ---- 文件与目录图标 ----
    if (name == QLatin1String("folder")) {
        return svgWrap(QStringLiteral("#D97706"), QStringLiteral(
            "<path d=\"M4 20h16a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z\" fill=\"#FEF3C7\"/>"));
    }
    if (name == QLatin1String("symlink")) {
        return svgWrap(QStringLiteral("#0284C7"), QStringLiteral(
            "<path d=\"M10 13a5 5 0 0 0 7.54.54l3-3a5 5 0 0 0-7.07-7.07l-1.72 1.71\"/>"
            "<path d=\"M14 11a5 5 0 0 0-7.54-.54l-3 3a5 5 0 0 0 7.07 7.07l1.71-1.71\"/>"));
    }
    if (name == QLatin1String("symlink-dangling")) {
        return svgWrap(QStringLiteral("#E11D48"), QStringLiteral(
            "<path d=\"M10 13a5 5 0 0 0 7.54.54l3-3a5 5 0 0 0-7.07-7.07l-1.72 1.71\"/>"
            "<path d=\"M14 11a5 5 0 0 0-7.54-.54l-3 3a5 5 0 0 0 7.07 7.07l1.71-1.71\"/>"
            "<path d=\"M4 4l16 16\"/>"));
    }
    if (name == QLatin1String("file-code")) {
        return svgWrap(QStringLiteral("#2563EB"), QStringLiteral(
            "<path d=\"M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8Z\" fill=\"#EFF6FF\"/>"
            "<path d=\"M14 2v6h6\"/>"
            "<path d=\"m10 13-2 2 2 2\"/>"
            "<path d=\"m14 13 2 2-2 2\"/>"));
    }
    if (name == QLatin1String("file-image")) {
        return svgWrap(QStringLiteral("#7C3AED"), QStringLiteral(
            "<rect x=\"3\" y=\"4\" width=\"18\" height=\"16\" rx=\"2\" fill=\"#F5F3FF\"/>"
            "<circle cx=\"8.5\" cy=\"9\" r=\"1.5\"/>"
            "<path d=\"m21 15-4.5-4.5L6 20\"/>"));
    }
    if (name == QLatin1String("file-archive")) {
        return svgWrap(QStringLiteral("#EA580C"), QStringLiteral(
            "<path d=\"M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8Z\" fill=\"#FFF7ED\"/>"
            "<path d=\"M14 2v6h6\"/>"
            "<path d=\"M10 10h2v2h-2zM10 14h2v2h-2z\"/>"));
    }
    if (name == QLatin1String("file-text")) {
        return svgWrap(QStringLiteral("#0D9488"), QStringLiteral(
            "<path d=\"M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8Z\" fill=\"#F0FDFA\"/>"
            "<path d=\"M14 2v6h6\"/>"
            "<path d=\"M8 13h8\"/>"
            "<path d=\"M8 17h6\"/>"));
    }
    // 默认 file
    return svgWrap(QStringLiteral("#64748B"), QStringLiteral(
        "<path d=\"M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8Z\" fill=\"#F8FAFC\"/>"
        "<path d=\"M14 2v6h6\"/>"));
}

QIcon renderSvgIcon(const QByteArray& svg) {
    QIcon icon;
    if (svg.isEmpty()) {
        return icon;
    }
    QSvgRenderer renderer(svg);
    if (!renderer.isValid()) {
        return icon;
    }
    constexpr int kSizes[] = {16, 20, 24, 32};
    for (int sz : kSizes) {
        QPixmap pm(sz * 2, sz * 2);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        renderer.render(&painter, QRectF(0, 0, sz * 2, sz * 2));
        pm.setDevicePixelRatio(2.0);
        icon.addPixmap(pm);
    }
    return icon;
}

} // namespace

QIcon appIcon(const QString& name) {
    static QHash<QString, QIcon> cache;
    const auto it = cache.constFind(name);
    if (it != cache.constEnd()) {
        return it.value();
    }
    QIcon icon = renderSvgIcon(svgMarkupFor(name));
    cache.insert(name, icon);
    return icon;
}

QString fileIconNameForFileName(const QString& fileName) {
    const QString lower = fileName.toLower();
    if (lower.endsWith(QLatin1String(".tar.gz")) ||
        lower.endsWith(QLatin1String(".tar.bz2")) ||
        lower.endsWith(QLatin1String(".tar.xz")) ||
        lower.endsWith(QLatin1String(".tar.zst"))) {
        return QStringLiteral("file-archive");
    }
    const int dot = lower.lastIndexOf(QLatin1Char('.'));
    if (dot < 0 || dot + 1 >= lower.size()) {
        return QStringLiteral("file");
    }
    const QString ext = lower.mid(dot + 1);
    static const QStringList kImg = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("gif"), QStringLiteral("bmp"), QStringLiteral("webp"),
        QStringLiteral("ico"), QStringLiteral("tif"), QStringLiteral("tiff"),
        QStringLiteral("svg")};
    if (kImg.contains(ext)) {
        return QStringLiteral("file-image");
    }
    static const QStringList kArchive = {
        QStringLiteral("zip"), QStringLiteral("tar"), QStringLiteral("gz"),
        QStringLiteral("tgz"), QStringLiteral("bz2"), QStringLiteral("tbz2"),
        QStringLiteral("xz"),  QStringLiteral("txz"), QStringLiteral("7z"),
        QStringLiteral("rar"), QStringLiteral("zst")};
    if (kArchive.contains(ext)) {
        return QStringLiteral("file-archive");
    }
    static const QStringList kCode = {
        QStringLiteral("py"),   QStringLiteral("cpp"),  QStringLiteral("cc"),
        QStringLiteral("c"),    QStringLiteral("h"),    QStringLiteral("hpp"),
        QStringLiteral("js"),   QStringLiteral("ts"),   QStringLiteral("tsx"),
        QStringLiteral("jsx"),  QStringLiteral("rs"),   QStringLiteral("go"),
        QStringLiteral("java"), QStringLiteral("sh"),   QStringLiteral("ps1"),
        QStringLiteral("bat"),  QStringLiteral("json"), QStringLiteral("yaml"),
        QStringLiteral("yml"),  QStringLiteral("toml"), QStringLiteral("xml"),
        QStringLiteral("html"), QStringLiteral("css"),  QStringLiteral("sql"),
        QStringLiteral("cmake")};
    if (kCode.contains(ext)) {
        return QStringLiteral("file-code");
    }
    static const QStringList kText = {
        QStringLiteral("txt"), QStringLiteral("md"),  QStringLiteral("log"),
        QStringLiteral("csv"), QStringLiteral("tsv"), QStringLiteral("ini"),
        QStringLiteral("cfg"), QStringLiteral("conf")};
    if (kText.contains(ext)) {
        return QStringLiteral("file-text");
    }
    return QStringLiteral("file");
}

} // namespace sshfm::ui
