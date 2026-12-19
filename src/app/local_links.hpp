#pragma once
#include "store.hpp"
#include <QHash>
#include <QMap>
#include <stop_token>

struct LinkedClip {
    QString directory, document, location;
    qint64 first, last;
};

// One index per recording in an export, shared by global and selection notes.
class LocalLinks {
  public:
    explicit LocalLinks(const QString& root) : root_(root) {}
    QString player(const Note& note, std::stop_token cancel);
    static void registerPlayer(bool existingOnly);
    static void rememberLibrary(const QString& directory);
    static LinkedClip resolve(const QString& url);
    static int play(const QString& url);

  private:
    QString root_;
    QHash<QString, QMap<qint64, qint64>> recordings_;
};
