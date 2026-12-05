// SPDX-FileCopyrightText: Copyright 2026 Peanuts Native contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Companion ratio's Rearrange: a page made for one screen shape laid out again, by the runtime,
// for a wider second screen. Nothing is scaled but the page's backgrounds: the extra width goes
// into the empty columns between the page's blocks of content (and its side margins), so each
// block keeps its own size and look and only moves sideways.
//
// This header is the pure planning half (no Widget, no runtime), so the rules are tested on
// their own (test/rearrange_test.cpp). ModRuntime::RearrangePages (mod_redraw.cpp) classifies a
// page's widgets into spans and applies the plan.

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace Core::Mods::Rearrange {

/// A piecewise-linear map of canvas x to rearranged x. Between two knots x moves linearly; before
/// the first and after the last it moves with the nearest knot (slope 1). No knots: no change.
struct Spread {
    std::vector<std::array<int32_t, 2>> knots; ///< {x, x'} with x strictly increasing

    [[nodiscard]] int32_t Map(int32_t x) const {
        if (knots.empty()) {
            return x;
        }
        if (x <= knots.front()[0]) {
            return x + knots.front()[1] - knots.front()[0];
        }
        if (x >= knots.back()[0]) {
            return x + knots.back()[1] - knots.back()[0];
        }
        const auto it = std::upper_bound(knots.begin(), knots.end(), x,
                                         [](int32_t v, const auto& k) { return v < k[0]; });
        const auto& b = *it;
        const auto& a = *(it - 1);
        const int64_t num = static_cast<int64_t>(x - a[0]) * (b[1] - a[1]);
        const int64_t den = b[0] - a[0];
        // Round to nearest, symmetric for either sign.
        const int64_t q = num >= 0 ? (num + den / 2) / den : -((-num + den / 2) / den);
        return a[1] + static_cast<int32_t>(q);
    }
    /// How far a point at x moves.
    [[nodiscard]] int32_t Shift(int32_t x) const {
        return Map(x) - x;
    }
};

/// The smallest extra width worth rearranging for (a pane within a few pixels of the page's own
/// shape keeps the page as authored), and the most: twice the page's width.
inline constexpr int32_t MinExtra = 8;

/// The canvas width a canvas_w x canvas_h page gets on a panel_w x panel_h pane: the pane's shape
/// at the page's own height, or 0 when the pane is not wider than the page (nothing to rearrange).
inline uint32_t RearrangedWidth(uint32_t panel_w, uint32_t panel_h, uint32_t canvas_w,
                                uint32_t canvas_h) {
    if (panel_w == 0 || panel_h == 0 || canvas_w == 0 || canvas_h == 0) {
        return 0;
    }
    const uint64_t w = (static_cast<uint64_t>(canvas_h) * panel_w + panel_h / 2) / panel_h;
    if (w < static_cast<uint64_t>(canvas_w) + MinExtra) {
        return 0;
    }
    return static_cast<uint32_t>(std::min<uint64_t>(w, static_cast<uint64_t>(canvas_w) * 2));
}

/// Plans the spread of a page canvas_w wide to new_w. `spans` are the x ranges {x0, x1} taken by
/// the page's blocks of content (clipped to the canvas here; empty or inverted ones are ignored).
/// Every block moves by whole pixels and keeps its size; the extra width goes to the columns no
/// block covers:
///   - the gaps between blocks share it in proportion to their width, at twice the weight of
///   - the two side margins together, whose share is split evenly between left and right, so the
///     page's content stays centred whichever side its margin happened to be on.
/// A page whose blocks cover every column is centred; a page with no blocks at all is scaled.
inline Spread PlanSpread(std::vector<std::array<int32_t, 2>> spans, int32_t canvas_w,
                         int32_t new_w) {
    Spread out;
    const int32_t extra = new_w - canvas_w;
    if (canvas_w <= 0 || extra <= 0) {
        return out;
    }
    std::erase_if(spans, [](const auto& s) { return s[1] <= s[0]; });
    std::ranges::sort(spans);
    std::vector<std::array<int32_t, 2>> blocks;
    for (const auto& s : spans) {
        const int32_t a = std::clamp(s[0], 0, canvas_w);
        const int32_t b = std::clamp(s[1], 0, canvas_w);
        if (b <= a) {
            continue;
        }
        if (!blocks.empty() && a <= blocks.back()[1]) {
            blocks.back()[1] = std::max(blocks.back()[1], b);
        } else {
            blocks.push_back({a, b});
        }
    }
    if (blocks.empty()) {
        out.knots = {{0, 0}, {canvas_w, new_w}};
        return out;
    }
    const int32_t left_margin = blocks.front()[0];
    const int32_t right_margin = canvas_w - blocks.back()[1];
    int64_t inner = 0;
    for (size_t i = 1; i < blocks.size(); ++i) {
        inner += blocks[i][0] - blocks[i - 1][1];
    }
    const int64_t margins = static_cast<int64_t>(left_margin) + right_margin;
    const int64_t weight = 2 * inner + margins;
    // The margins' share (all of it when nothing has a weight: centred), split evenly.
    const int32_t to_margins =
        weight == 0 ? extra
                    : static_cast<int32_t>((static_cast<int64_t>(extra) * margins + weight / 2) / weight);
    const int32_t to_inner = extra - to_margins;
    const int32_t left = to_margins / 2;
    // Knots, left to right: the left margin, each gap between blocks, the right margin.
    if (left_margin > 0) {
        out.knots.push_back({0, 0});
    }
    out.knots.push_back({left_margin, left_margin + left});
    int32_t given = left;
    int64_t seen = 0;
    for (size_t i = 1; i < blocks.size(); ++i) {
        const int32_t g0 = blocks[i - 1][1];
        const int32_t g1 = blocks[i][0];
        out.knots.push_back({g0, g0 + given});
        seen += g1 - g0;
        // Cumulative rounding: the gaps' shares always add up to exactly to_inner.
        given = left + static_cast<int32_t>((static_cast<int64_t>(to_inner) * seen + inner / 2) / inner);
        out.knots.push_back({g1, g1 + given});
    }
    const int32_t b = blocks.back()[1];
    if (b > out.knots.back()[0]) {
        out.knots.push_back({b, b + given});
    }
    if (right_margin > 0) {
        out.knots.push_back({canvas_w, canvas_w + extra});
    }
    return out;
}

/// A page background (or any other block nearly as wide as the page) is scaled with the page
/// rather than moved: at least this share of the page's width, in percent.
inline constexpr int32_t WidePercent = 85;

[[nodiscard]] inline bool IsWide(int32_t span_w, int32_t canvas_w) {
    return static_cast<int64_t>(span_w) * 100 >= static_cast<int64_t>(canvas_w) * WidePercent;
}

/// x scaled from a canvas_w page to a new_w one, rounded to nearest.
[[nodiscard]] inline int32_t Scale(int32_t x, int32_t canvas_w, int32_t new_w) {
    const int64_t num = static_cast<int64_t>(x) * new_w;
    return static_cast<int32_t>(num >= 0 ? (num + canvas_w / 2) / canvas_w
                                         : -((-num + canvas_w / 2) / canvas_w));
}

} // namespace Core::Mods::Rearrange
