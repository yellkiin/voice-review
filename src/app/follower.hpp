#pragma once
#include <windows.h>
#include <QPoint>
#include <QRect>
#include <functional>
#include <optional>
#include <vector>
class Follower {
  public:
    explicit Follower(HWND panel, std::function<void(HWND)> foreground, std::function<void()> selection);
    ~Follower();
    void attach(HWND target);
    HWND target() const {
        return target_;
    }
    void align(bool expand = false);
    void rememberPosition();
    void resetPosition();
    void keepAbove();
    void fold();
    void setCompactCallback(std::function<void(bool)> callback) {
        compact_ = std::move(callback);
    }
    void suspend(bool on) {
        suspended_ = on;
    }
    static constexpr UINT eventMessage = WM_APP + 46;
    void dispatch(UINT event, HWND window);

  private:
    HWND panel_{}, target_{};
    std::function<void(HWND)> foreground_;
    std::function<void()> selection_;
    std::function<void(bool)> compact_;
    std::vector<HWINEVENTHOOK> hooks_;
    enum class Layout { Automatic, Toolbar, Sidebar };
    Layout layout_ = Layout::Automatic;
    std::optional<QPoint> offset_;
    bool suspended_ = false;
};
