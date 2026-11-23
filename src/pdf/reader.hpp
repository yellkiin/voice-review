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
