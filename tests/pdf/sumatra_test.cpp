#include "pdf/reader.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <cstdio>
#include <iostream>

// Interactive test driver for sumatra-live.py. All documents and the reader profile belong to the
// fixture.
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().size() != 3)
        return 2;
    try {
        SumatraReview review(app.arguments().at(1), app.arguments().at(2));
        QList<voice::Selection> saved;
        review.open(saved);
        std::pair<SumatraReview*, HWND> host{&review, nullptr};
        QElapsedTimer timeout;
        timeout.start();
        while (!host.second && timeout.elapsed() < 15000) {
            EnumWindows(
                [](HWND w, LPARAM ctx) -> BOOL {
                    auto& info = *reinterpret_cast<std::pair<SumatraReview*, HWND>*>(ctx);
                    if (info.first->owns(w)) {
                        info.second = w;
                        return FALSE;
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&host));
            QThread::msleep(50);
        }
        if (!host.second)
            throw std::runtime_error("Sumatra review frame not found");
        auto w = host.second;
        std::cout << quintptr(w) << std::endl;
        std::string cmd;
        while (std::getline(std::cin, cmd)) {
            if (cmd == "end") {
                PostMessageW(w, WM_CLOSE, 0, 0);
                break;
            }
            if (cmd == "capture") {
                try {
                    auto mark = review.capture(w);
                    if (!mark) {
                        std::cout << "empty" << std::endl;
                        continue;
                    }
                    saved.append(*mark);
                    review.setHighlights(w, saved);
                    QJsonObject result{{"quote", QString::fromStdWString(mark->quote)},
                                       {"token", QString::fromStdWString(mark->token)},
                                       {"source", QString::fromStdWString(mark->path)},
                                       {"working", review.workingFile()}};
                    std::cout << QJsonDocument(result).toJson(QJsonDocument::Compact).constData()
                              << std::endl;
                } catch (const std::exception& e) {
                    std::cout << "error " << e.what() << std::endl;
                }
            } else if (cmd == "hide") {
                review.setHighlights(w, {});
                std::cout << "hidden" << std::endl;
            } else if (cmd == "restore") {
                review.setHighlights(w, saved);
                std::cout << "restored" << std::endl;
            } else if (cmd == "locate")
                std::cout << (review.reveal(w, saved.back()) ? "located" : "unverified") << std::endl;
            else if (cmd == "locate-first")
                std::cout << (review.reveal(w, saved.front()) ? "located" : "unverified") << std::endl;
            else if (cmd == "reopen") {
                SumatraReview other(app.arguments().at(1), app.arguments().at(2));
                other.open(saved);
                std::cout << (other.window() == w ? "reused" : "other") << std::endl;
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
