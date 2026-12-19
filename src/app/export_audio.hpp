#pragma once
#include "store.hpp"
#include <QHash>
#include <algorithm>

enum class ReportAudio { LocalLinks, SharedWav, SeparateWav };

// The preview and WAV renderer must agree on which attachments a report contains.
class ExportAudio {
  public:
    static constexpr qint64 volumeSamples = 16000LL * 60 * 60 * 24;

    explicit ExportAudio(const QList<Note>& notes) {
        for (const auto& n : notes)
            if (n.kind == "full" && n.end > n.start)
                full_[n.recording].append({n.start, n.end});
    }
    bool covered(const Note& n) const {
        if (n.kind != "clip" || n.end <= n.start)
            return false;
        const auto spans = full_.constFind(n.recording);
        return spans != full_.cend() &&
               std::any_of(spans->cbegin(), spans->cend(), [&](const auto& span) {
                   return span.first <= n.start && span.second >= n.end;
               });
    }

  private:
    QHash<QString, QList<QPair<qint64, qint64>>> full_;
};
