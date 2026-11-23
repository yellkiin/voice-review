#include "word_scroll.hpp"
#include <cstdio>

int main() {
    using namespace voice::word_scroll;
    std::vector<Row> view(144);
    for (size_t y = 0; y < view.size(); ++y)
        for (size_t x = 0; x < 4; ++x)
            view[y][x] = float(((y + 3) * (y + 11 + x * 17) + x * 67) % 89);
    auto rows = std::span<const Row>(view);
    auto a = matchRows(rows.subspan(55, 32), rows.subspan(19, 100));
    auto b = matchRows(rows.subspan(30, 32), rows.subspan(20, 89));
    if (!a || *a != 36 || !b || *b != 10)
        return 1;
    std::vector<Row> duplicate(view.begin(), view.begin() + 32);
    duplicate.insert(duplicate.end(), view.begin(), view.begin() + 32);
    if (matchRows(rows.first(32), duplicate))
        return 2;
    std::vector<Row> blank(60);
    if (matchRows(std::span<const Row>(blank).first(24), blank))
        return 3;
    std::vector<Row> verticalBars(60, Row{50, 160, 20, 32});
    if (matchRows(std::span<const Row>(verticalBars).first(24), verticalBars))
        return 4;
    RestingLines original{{{1, 9}, {60, 100, 180, 125}}, {{14, 20}, {60, 300, 180, 325}}};
    std::vector<voice::WordLine> moved{{14, 20, {60, 220, 180, 245}}, {29, 35, {60, 420, 180, 445}}};
    if (verticalTranslation(original, moved, 320) != -80)
        return 5;
    std::vector<RECT> painted;
    projectCommon(original, moved, -30, painted);
    if (painted.size() != 1 || painted[0].top != 270 || painted[0].bottom != 295)
        return 6;
    moved[0].box.right += 2; // Word reflowed or zoomed.
    if (verticalTranslation(original, moved, 320))
        return 7;
    moved[0] = {14, 20, {60, -500, 180, -475}};
    if (verticalTranslation(original, moved, 320))
        return 8;
    moved.erase(moved.begin()); // New page has no common original text span.
    if (verticalTranslation(original, moved, 320))
        return 9;
    puts("PASS distinct scroll offsets; ambiguous rows, entering/leaving lines, zoom and page jumps");
}
