#pragma once
#include "hosts.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <map>
#include <span>
#include <vector>

namespace voice::word_scroll {
// Horizontal ink-edge strengths per row. Four strips distinguish nearby lines
// without retaining their pixels, characters, or colour.
using Row = std::array<float, 4>;

using RestingLines = std::map<std::pair<long, long>, RECT>;
// Each rectangle retains the original Word character span. A newly exposed
// line, a zoom or a page jump cannot inherit another note's screen position.
inline std::optional<int> verticalTranslation(const RestingLines& previous,
                                              std::span<const WordLine> current, int limit,
                                              int lastVerified = 0) {
    std::optional<int> delta;
    for (const auto& line : current) {
        auto found = previous.find({line.first, line.last});
        if (found == previous.end())
            continue;
        const auto& a = found->second;
        const auto& b = line.box;
        int dy = b.top - a.top;
        if (a.left != b.left || a.right != b.right || b.bottom - a.bottom != dy ||
            std::abs(dy - lastVerified) > limit || (delta && dy != *delta))
            return {};
        delta = dy;
    }
    return delta;
}
inline void projectCommon(const RestingLines& previous, std::span<const WordLine> current, int actual,
                          std::vector<RECT>& boxes) {
    boxes.clear();
    for (const auto& line : current) {
        auto found = previous.find({line.first, line.last});
        if (found == previous.end())
            continue;
        auto box = found->second;
        box.top += actual;
        box.bottom += actual;
        boxes.push_back(box);
    }
}
inline std::optional<int> matchRows(std::span<const Row> reference, std::span<const Row> sample) {
    if (reference.empty() || sample.size() < reference.size())
        return {};
    Row means{};
    for (const auto& row : reference)
        for (size_t x = 0; x < 4; ++x)
            means[x] += row[x] / reference.size();
    std::vector<Row> centred(reference.begin(), reference.end());
    double refEnergy = 0;
    for (auto& row : centred)
        for (size_t x = 0; x < 4; ++x) {
            row[x] -= means[x];
            refEnergy += double(row[x]) * row[x];
        }
    if (refEnergy < 100)
        return {};
    std::vector<float> scores(sample.size() - reference.size() + 1);
    for (size_t offset = 0; offset < scores.size(); ++offset) {
        double dot = 0, energy = 0;
        std::array<double, 4> sums{};
        for (size_t y = 0; y < reference.size(); ++y)
            for (size_t i = 0; i < 4; ++i) {
                const double v = sample[offset + y][i];
                dot += centred[y][i] * v;
                sums[i] += v;
                energy += v * v;
            }
        for (double sum : sums)
            energy -= sum * sum / reference.size();
        scores[offset] = energy > 100 ? float(dot / std::sqrt(refEnergy * energy)) : 0.f;
    }
    int best = static_cast<int>(std::max_element(scores.begin(), scores.end()) - scores.begin());
    if (scores[best] < .88f)
        return {};
    for (int i = 0; i < static_cast<int>(scores.size()); ++i)
        if (std::abs(i - best) > 3 && scores[i] > scores[best] - .025f)
            return {};
    return best;
}
} // namespace voice::word_scroll
