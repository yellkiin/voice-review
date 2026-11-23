#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace voice {
struct Selection {
    std::wstring path, host, location, quote, token;
};
// Call on an STA worker with a retained top-level host HWND.
// Throws std::runtime_error if the target cannot be identified or is busy.
Selection captureSelection(HWND target);
// Read-only. True only if the exact live target is already selected.
bool revealVerified(HWND target, const Selection& original) noexcept;
// User-initiated candidate navigation. The public VS Code API has no atomic
// compare-version-and-reveal operation; this must not be labeled verified.
bool revealCandidate(HWND target, const Selection& original) noexcept;
enum class AnchorState { Verified, Unverified, Deleted };
// Historical identity only. Verified does not authorize automatic navigation.
AnchorState anchorState(HWND target, const Selection& original) noexcept;
} // namespace voice
