// SPDX-FileCopyrightText: Copyright 2026 Peanuts Native contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Companion ratio's Rearrange: the pure planning rules (mods/mod_rearrange.h). Exit 0 and "ok", or
// the first rule broken. Plain C++20, no runtime: `ctest` runs it with the other host tests.

#include <cstdio>
#include <cstdlib>
#include <string>

#include "../mods/mod_rearrange.h"

using namespace Core::Mods::Rearrange;

static int failures = 0;

static void Eq(long long got, long long want, const std::string& what) {
    if (got != want) {
        std::printf("FAIL %s: got %lld, want %lld\n", what.c_str(), got, want);
        ++failures;
    }
}

int main() {
    // The width a page gets: the pane's shape at the page's own height.
    Eq(RearrangedWidth(1280, 960, 1240, 1080), 1440, "Thor page on a 4:3 pane");
    Eq(RearrangedWidth(1800, 1350, 1240, 1080), 1440, "Thor page on the Duo's 4:3 pane");
    Eq(RearrangedWidth(1240, 1080, 1240, 1080), 0, "same shape: nothing to do");
    Eq(RearrangedWidth(1244, 1080, 1240, 1080), 0, "a few pixels wider: nothing to do");
    Eq(RearrangedWidth(1080, 1240, 1240, 1080), 0, "a narrower pane: nothing to do (canvas_alt's job)");
    Eq(RearrangedWidth(4000, 1000, 1240, 1080), 2480, "at most twice the page");
    Eq(RearrangedWidth(0, 0, 1240, 1080), 0, "no pane yet");

    // No blocks at all: the page is scaled.
    {
        const Spread s = PlanSpread({}, 1000, 1200);
        Eq(s.Map(0), 0, "empty page: left edge");
        Eq(s.Map(500), 600, "empty page: middle");
        Eq(s.Map(1000), 1200, "empty page: right edge");
    }

    // Two columns: blocks 100..400 and 600..900 on a 1000 page, margins 100 + 100, gap 200. The
    // gap weighs twice: 200 extra goes 67 to the margins (33 left, 34 right) and 133 to the gap.
    // Each block moves whole and keeps its width.
    {
        const Spread s = PlanSpread({{100, 400}, {600, 900}}, 1000, 1200);
        Eq(s.Shift(100), 33, "left block moves by the left margin's share");
        Eq(s.Shift(399), 33, "left block moves whole");
        Eq(s.Map(400) - s.Map(100), 300, "left block keeps its width");
        Eq(s.Shift(600), 166, "right block moves by the margin's and the gap's shares");
        Eq(s.Map(900) - s.Map(600), 300, "right block keeps its width");
        Eq(s.Map(1000), 1200, "the right edge is the new edge");
        Eq(s.Map(500), 600, "the middle of the gap stays the middle");
        Eq(s.Map(1200), 1400, "past the page: moves with the edge");
        Eq(s.Map(-20), -20, "before the page: stays");
    }

    // Blocks flush with both edges: they stay flush, the one gap takes all the width.
    {
        const Spread s = PlanSpread({{0, 300}, {700, 1000}}, 1000, 1240);
        Eq(s.Shift(0), 0, "flush left stays");
        Eq(s.Shift(299), 0, "flush left block whole");
        Eq(s.Shift(700), 240, "flush right moves the whole extra");
        Eq(s.Map(1000), 1240, "flush right ends at the new edge");
    }

    // Overlapping and touching spans are one block; inverted or empty ones are ignored; spans
    // past the page are clipped to it.
    {
        const Spread s = PlanSpread({{200, 500}, {450, 700}, {700, 800}, {900, 850}, {300, 300}, {-50, 100}}, 1000, 1100);
        // Blocks: 0..100 (clipped), 200..800. Gap 100..200 (weight 200), right margin 200 (weight
        // 200). Extra 100: 50 to the margins (25 each side), 50 to the gap.
        Eq(s.Shift(0), 25, "the margins' share is split: content stays centred");
        Eq(s.Shift(99), 25, "first block whole");
        Eq(s.Shift(200), 75, "merged block moves by the gap's share too");
        Eq(s.Shift(799), 75, "merged block whole");
        Eq(s.Map(1000), 1100, "right edge");
    }

    // Content flush with one edge, a small margin at the other (a full-page layout): centred, not
    // pushed all the way to one side by that margin.
    {
        const Spread s = PlanSpread({{8, 1240}}, 1240, 1440);
        Eq(s.Shift(8), 100, "one-sided margin: centred");
        Eq(s.Map(1240), 1340, "one-sided margin: the right side");
    }

    // A page whose blocks cover every column: centred.
    {
        const Spread s = PlanSpread({{0, 1000}}, 1000, 1200);
        Eq(s.Shift(0), 100, "covered page: centred");
        Eq(s.Shift(1000), 100, "covered page: centred, right side");
    }

    // The shares always add up to the extra width exactly (cumulative rounding), however the gaps
    // divide it.
    {
        const Spread s = PlanSpread({{10, 20}, {33, 40}, {57, 90}}, 97, 211);
        Eq(s.Map(97), 211, "odd shares add up");
        Eq(s.Map(40) - s.Map(33), 7, "odd shares: blocks keep their width");
        Eq(s.Map(90) - s.Map(57), 33, "odd shares: last block keeps its width");
    }

    // Nothing to spread: an identity map.
    {
        const Spread s = PlanSpread({{100, 200}}, 1000, 1000);
        Eq(s.Map(150), 150, "no extra width");
        Eq(static_cast<long long>(s.knots.size()), 0, "no knots");
    }

    // Wide: a background (85% of the page or more) is scaled, not moved.
    Eq(IsWide(1240, 1240), 1, "the whole page is wide");
    Eq(IsWide(1054, 1240), 1, "85% is wide");
    Eq(IsWide(1053, 1240), 0, "under 85% is a block");
    Eq(Scale(1240, 1240, 1440), 1440, "scale: right edge");
    Eq(Scale(620, 1240, 1440), 720, "scale: middle");
    Eq(Scale(-260, 1240, 1440), -302, "scale: off the page, rounded");

    if (failures != 0) {
        std::printf("%d failed\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("ok\n");
    return EXIT_SUCCESS;
}
