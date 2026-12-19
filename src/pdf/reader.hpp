#pragma once
#include "host/hosts.hpp"
#include <QList>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>

class PdfReader final : public QWidget {
  public:
    explicit PdfReader(const QString& path);
    ~PdfReader() override;
    std::optional<voice::Selection> selection() const;
    bool reveal(const voice::Selection& anchor);
    void setHighlights(const QList<voice::Selection>& anchors);
    std::function<void()> onSelectionChanged, onWindowChanged;

  protected:
    bool event(QEvent* event) override;

  private:
    struct Data;
    std::unique_ptr<Data> data_;
};

// Sumatra displays a native annotated working copy. Library entries always name the source PDF.
class SumatraReview {
  public:
    static QString executable();
    SumatraReview(QString source, const QString& library);
    ~SumatraReview();
    bool owns(HWND frame) const;
    HWND window() const;
    bool present(HWND frame, HWND sidebar, bool maximize) const;
    bool isSource(const QString& file) const;
    void open(const QList<voice::Selection>& notes);
    std::optional<voice::Selection> capture(HWND frame);
    bool reveal(HWND frame, const voice::Selection& selection);
    bool setHighlights(HWND frame, const QList<voice::Selection>& notes);
    QString workingFile() const;

  private:
    struct Data;
    std::unique_ptr<Data> data_;
};
