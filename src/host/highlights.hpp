#pragma once
#include "hosts.hpp"
#include <memory>

namespace voice {
class HostHighlights {
  public:
    HostHighlights();
    ~HostHighlights();
    void set(HWND host, std::wstring document, std::vector<Selection> notes);

  private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
} // namespace voice
