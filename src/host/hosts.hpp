#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <stop_token>
#include <vector>

namespace voice {
struct Selection {
    std::wstring path, host, location, quote, token;
};
// Call on an STA worker with a retained top-level host HWND.
// Throws std::runtime_error if the target cannot be identified or is busy.
Selection captureSelection(HWND target);
// Saved file displayed by this native window, including a plain caret. Unsupported hosts return {}.
std::wstring documentPath(HWND target);
std::wstring fileContentDigest(const std::wstring& path);
// Read-only. True only if the exact live target is already selected.
bool revealVerified(HWND target, const Selection& original) noexcept;
// User-initiated candidate navigation. The public VS Code API has no atomic
// compare-version-and-reveal operation; this must not be labeled verified.
bool revealCandidate(HWND target, const Selection& original) noexcept;
enum class AnchorState { Verified, Unverified, Deleted };
// Historical identity only. Verified does not authorize automatic navigation.
AnchorState anchorState(HWND target, const Selection& original) noexcept;
struct WordLine {
    long first, last;
    RECT box;
};
// Screen pixels from the saved Office view. These calls leave the host selection unchanged.
std::vector<RECT> officeHighlightRects(HWND target, const std::wstring& path,
                                       const std::vector<Selection>& notes, std::stop_token cancel = {},
                                       std::vector<WordLine>* wordLines = nullptr);
int setCodeHighlights(HWND target, const std::wstring& path, const std::vector<Selection>& notes);
bool revealOffice(HWND target, const Selection& original) noexcept;
bool revealSource(HWND target, const Selection& original) noexcept;
} // namespace voice
