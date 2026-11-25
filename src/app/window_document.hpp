#pragma once
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

inline bool matchesDocumentWindow(const QString& requested, const QString& title,
                                  const QString& nativePath) {
    const auto path = QDir::cleanPath(requested);
    if (!nativePath.isEmpty())
        return path.compare(QDir::cleanPath(nativePath), Qt::CaseInsensitive) == 0;
    // Editors without a document API can identify an explicitly opened file in the title.
    static const QRegularExpression separator(QStringLiteral("\\s+[-–—·]\\s+"));
    auto caption = title.trimmed();
    if (caption.startsWith('*') || caption.startsWith(QChar(0x25cf)))
        caption = caption.mid(1).trimmed();
    const auto filename = QFileInfo(path).fileName();
    auto matches = [&](const QString& candidate) {
        return candidate.compare(filename, Qt::CaseInsensitive) == 0 ||
               QDir::cleanPath(candidate).compare(path, Qt::CaseInsensitive) == 0;
    };
    if (matches(caption))
        return true;
    const auto suffix = caption.lastIndexOf(separator);
    return suffix >= 0 && matches(caption.left(suffix));
}
