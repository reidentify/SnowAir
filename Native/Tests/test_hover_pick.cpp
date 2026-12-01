// Portable C++20 unit & simulation test suite for HoverPickLogic.h
// Build & run on Linux/macOS/Windows:
//   g++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined Native/Tests/test_hover_pick.cpp -o /tmp/test_hover_pick && /tmp/test_hover_pick

#include "../Src/Win/HoverPickLogic.h"
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char* name)
{
	if (cond) {
		++g_pass;
		std::printf("[PASS] %s\n", name);
	} else {
		++g_fail;
		std::printf("[FAIL] %s\n", name);
	}
}

using namespace HoverPick;

struct MockNode {
	Box rect;
	std::vector<int> kids;
	ExpandStatus expandStatus{ ExpandStatus::Ok };
	bool failed{ false };
};

// Reproduces the exact GitHub file-list DOM tree in Chromium:
//   Window -> [Main(FileTable -> Row -> Cell -> TextLink), EmptyWrapperOverlay]
void testGitHubDomMultiBranchAndWheel()
{
	const Box mon{ 0, 0, 1920, 1080 };
	const Box winBox{ 0, 0, 1920, 1040 };
	const Box docBox{ 0, 80, 1920, 3200 };       // taller than screen
	const Box mainWrap{ 0, 80, 1920, 2900 };     // near-duplicate of docBox once clipped to monitor
	const Box repoCard{ 220, 140, 1700, 1800 };  // main repo card
	const Box tableBox{ 240, 220, 1400, 860 };   // GitHub file list <table>
	const Box rowBox{ 240, 300, 1400, 342 };     // single file row <tr>
	const Box cellBox{ 260, 302, 520, 340 };     // filename <td>
	const Box textBox{ 260, 301, 390, 341 };     // 1px HiDPI / line-height overhang above & below <td>
	const Box portalOverlay{ 10, 80, 1910, 1030 }; // React/Chromium non-exact-rect wrapper after main

	const Pt ptText{ 310, 320 };
	const Pt ptBlankInRow{ 720, 320 };  // blank space between filename and commit message
	const Pt ptBlankInTable{ 720, 500 };

	// Scenario 1: Multi-branch reverse-Z walk escapes non-exact-rect wrapper (old code dead-ended!)
	std::vector<MockNode> nodes{
		/*0 win*/         { winBox,        { 1, 7 } },
		/*1 doc*/         { docBox,        { 2 } },
		/*2 repoCard*/    { repoCard,      { 3 } },
		/*3 table*/       { tableBox,      { 4 } },
		/*4 row*/         { rowBox,        { 5 } },
		/*5 cell*/        { cellBox,       { 6 } },
		/*6 text*/        { textBox,       {} },
		/*7 overlay*/     { portalOverlay, {} }, // later sibling, >50% of parent, not exact rectEqual!
	};

	const auto walkText = walkTreeMultiBranch(
		0, ptText, WalkConfig{},
		[&](int i) { return nodes[i].expandStatus; },
		[&](int i) -> const std::vector<int>& { return nodes[i].kids; },
		[&](int i) { return nodes[i].rect; },
		[] { return false; },
		[](int) {});

	check(walkText.bestNode == 6 && walkText.backtracksUsed == 1,
		"Bug6: reverse-Z walk escapes non-exact-rect React/Chromium overlay wrapper to hit GitHub filename");

	// Scenario 2: Same tree on non-text whitespace inside row hits <tr> (node 4), NEVER full window
	const auto walkBlank = walkTreeMultiBranch(
		0, ptBlankInRow, WalkConfig{},
		[&](int i) { return nodes[i].expandStatus; },
		[&](int i) -> const std::vector<int>& { return nodes[i].kids; },
		[&](int i) { return nodes[i].rect; },
		[] { return false; },
		[](int) {});

	check(walkBlank.bestNode == 4,
		"Bug6: hovering non-text whitespace inside GitHub row stably hits <tr> instead of full window");

	// Scenario 3: Z-order foreground occlusion guard (floating popup menu over GitHub page)
	const Box popupBox{ 250, 200, 560, 520 };
	const Box menuItemBox{ 256, 304, 554, 336 };
	std::vector<MockNode> popupTree{
		/*0 win*/       { winBox,      { 1, 4 } },
		/*1 bgTable*/   { tableBox,    { 2 } },
		/*2 bgRow*/     { rowBox,      { 3 } },
		/*3 bgTinyTxt*/ { textBox,     {} },   // smaller (130x40), but BEHIND popup!
		/*4 fgPopup*/   { popupBox,    { 5 } },
		/*5 fgItem*/    { menuItemBox, {} },   // 298x32 foreground menu item ON TOP
	};
	const auto walkPopup = walkTreeMultiBranch(
		0, ptText, WalkConfig{},
		[&](int i) { return popupTree[i].expandStatus; },
		[&](int i) -> const std::vector<int>& { return popupTree[i].kids; },
		[&](int i) { return popupTree[i].rect; },
		[] { return false; },
		[](int) {});

	check(walkPopup.bestNode == 5 && walkPopup.backtracksUsed == 0,
		"Z-order guard: foreground popup menu item blocks bleed-through to smaller background text");

	// Scenario 4: Compact floating button (<50% parent area) does not bleed through to card behind it
	const Box cardBox{ 200, 200, 700, 500 };
	const Box closeBtn{ 650, 210, 686, 246 };
	const Box behindIcon{ 658, 218, 678, 238 };
	std::vector<MockNode> btnTree{
		/*0 card*/      { cardBox,    { 1, 2 } },
		/*1 behind*/    { behindIcon, {} },
		/*2 closeBtn*/  { closeBtn,   {} },
	};
	const auto walkBtn = walkTreeMultiBranch(
		0, Pt{ 668, 228 }, WalkConfig{},
		[&](int i) { return btnTree[i].expandStatus; },
		[&](int i) -> const std::vector<int>& { return btnTree[i].kids; },
		[&](int i) { return btnTree[i].rect; },
		[] { return false; },
		[](int) {});
	check(walkBtn.bestNode == 2 && walkBtn.backtracksUsed == 0,
		"Z-order guard: compact foreground button stops backtracking to element behind it");

	// Scenario 5: Bug 2 + Bug 3 — 1px DPI overhang + monitor clipping BEFORE dedup
	// Raw ancestors include docBox & mainWrap (both clip to 1920x1000 on monitor -> must dedup to 1 notch!)
	const auto merged = mergeLeafAndAncestors(
		textBox,
		/*msaaAncestors*/ { cellBox, rowBox },
		/*drilled*/       { tableBox, docBox, winBox },
		/*rawAncestors*/  { mainWrap, repoCard },
		/*baseBounds*/    winBox);
	const auto ladder = clipAndNormalizePath(merged, mon, ptText);

	// Expected clean monotonic ladder (overflowing DOM nodes clipped cleanly to winBox above taskbar!):
	// [0] textBox -> [1] cellBox -> [2] rowBox -> [3] tableBox -> [4] repoCard(winBox) -> [5] docBox(winBox) -> [6] winBox
	// (mainWrap collapsed into docBox because after clipping they are identical!)
	check(ladder.size() == 7,
		"Bug3: clip-before-dedup keeps all 7 distinct monotonic layers and collapses post-clip duplicate wrapper");
	check(equal(ladder[0], textBox) && equal(ladder[1], cellBox) && equal(ladder[2], rowBox)
		&& equal(ladder[3], tableBox) && equal(ladder[4], intersect(repoCard, winBox))
		&& equal(ladder[5], intersect(docBox, winBox)) && equal(ladder[6], winBox),
		"Bug2+Bug3: stepless wheel ladder progresses text -> cell -> row -> table -> card -> viewport -> window");

	// Verify strict monotonic area growth across every single wheel notch
	bool strictlyIncreasing = true;
	for (size_t i = 1; i < ladder.size(); ++i) {
		if (area(ladder[i]) <= area(ladder[i - 1])) strictlyIncreasing = false;
	}
	check(strictlyIncreasing,
		"Bug3: every wheel notch strictly increases area (zero dead duplicate notches)");

	// Scenario 6: Bug 1 — progress callback with coarser [doc, win] MUST NOT clobber hoverPath_
	std::vector<Box> uiHoverPath = ladder;
	Box uiHoverTarget = ladder[0];
	const std::vector<Box> coarseProgress{ intersect(docBox, winBox), winBox };
	if (shouldAcceptProgress(uiHoverTarget, coarseProgress)) {
		uiHoverPath = coarseProgress;
		uiHoverTarget = coarseProgress.front();
	}
	check(uiHoverPath.size() == 7 && equal(uiHoverPath[1], cellBox),
		"Bug1: coarse progress callback rejected BEFORE mutating hoverPath_ (no silent full-page hijack)");

	// Finer progress IS accepted when refining from table down to text
	check(shouldAcceptProgress(tableBox, { textBox, cellBox, rowBox, tableBox }),
		"Bug1: genuinely finer progress callback still accepted");

	// Scenario 7: Bug 4B — wheelHover locks NEW enlarged parent rect, not old tiny child!
	int level = 0;
	const auto s1 = applyWheelStep(uiHoverPath, level, +1);
	check(s1.changed && s1.nextLevel == 1 && equal(s1.target, cellBox) && equal(s1.lockRect, cellBox),
		"Bug4B: wheel up 0->1 selects cell and locks hoverLockRect_ to cellBox (not old textBox)");

	// User drifts cursor 20px inside cellBox (outside old textBox) -> still inside lockRect!
	const Pt driftedInCell{ 450, 320 };
	check(!containsPt(textBox, driftedInCell) && containsPt(s1.lockRect, driftedInCell),
		"Bug4B: slight cursor drift while scrolling stays locked inside enlarged parent instead of resetting to 0");

	// Step further up: cell -> row -> table -> card -> viewport -> window (one notch each!)
	const auto s2 = applyWheelStep(uiHoverPath, s1.nextLevel, +1);
	const auto s3 = applyWheelStep(uiHoverPath, s2.nextLevel, +1);
	const auto s4 = applyWheelStep(uiHoverPath, s3.nextLevel, +1);
	check(s2.changed && equal(s2.target, rowBox)
		&& s3.changed && equal(s3.target, tableBox)
		&& s4.changed && equal(s4.target, intersect(repoCard, winBox)),
		"Bug4B: consecutive wheel-up notches step smoothly cell -> row -> table -> repoCard");

	// Step back down smoothly
	const auto sDown = applyWheelStep(uiHoverPath, s3.nextLevel, -1);
	check(sDown.changed && sDown.nextLevel == 2 && equal(sDown.target, rowBox)
		&& equal(sDown.lockRect, rowBox),
		"Bug4B: wheel-down steps smoothly table -> row and locks row");

	// Scenario 8: Bug 4A — WheelDetentAccumulator handles standard mice, high-res mice, touchpads, and reversal
	WheelDetentAccumulator acc;
	const float thresh100 = 55.f;
	const float thresh150 = 55.f * 1.5f;

	// Standard 100% DPI mouse (60.f per physical notch) triggers immediately on every click
	check(acc.feed(60.f, thresh100, 1000) == 1 && acc.feed(60.f, thresh100, 1040) == 1,
		"Bug4A: standard mouse 1-notch (60.f) triggers immediately with zero lag");

	// Precision touchpad / high-res mouse sending 15.f micro-ticks (needs 4 ticks for 1 step)
	acc.reset();
	const int t1 = acc.feed(15.f, thresh100, 2000);
	const int t2 = acc.feed(15.f, thresh100, 2010);
	const int t3 = acc.feed(15.f, thresh100, 2020);
	const int t4 = acc.feed(15.f, thresh100, 2030);
	check(t1 == 0 && t2 == 0 && t3 == 0 && t4 == 1,
		"Bug4A: precision touchpad 4x15.f sub-ticks accumulate cleanly into exactly 1 level step");

	// Direction reversal immediately discards stale opposite remainder
	check(acc.feed(30.f, thresh100, 2040) == 0 && acc.feed(-60.f, thresh100, 2050) == -1,
		"Bug4A: direction flip resets accumulator so zooming back down feels instant");

	// Fast inertia burst (e.g., 240.f in one WM_MOUSEWHEEL) capped to 1 step so it never blasts straight to root
	acc.reset();
	check(acc.feed(240.f, thresh100, 3000) == 1,
		"Bug4A: huge single-event inertia burst capped to 1 step per callback");

	// High-DPI (150%, notch = 90.f)
	acc.reset();
	check(acc.feed(90.f, thresh150, 4000) == 1,
		"Bug4A: 150% DPI scaling notch (90.f vs 82.5.f threshold) triggers cleanly");

	// Scenario 9: Bug 5 — expandNode timeout MUST NOT mark node failed=true
	check(!shouldMarkNodeFailed(/*isTimeout*/ true, /*deadlineReached*/ false),
		"Bug5: UIA timeout returns Pending instead of poisoning node.failed=true");
	check(!shouldMarkNodeFailed(/*isTimeout*/ false, /*deadlineReached*/ true),
		"Bug5: 168ms deadline expiry returns Pending instead of poisoning node.failed=true");
	check(shouldMarkNodeFailed(/*isTimeout*/ false, /*deadlineReached*/ false),
		"Bug5: genuine non-timeout COM rejection still marks node failed");

	// Scenario 10: Bug 6B — MSAA full-viewport CHILDID_SELF must NEVER overwrite smaller UIA container
	const Box viewportBox{ 0, 80, 1920, 1040 };
	check(!shouldAcceptMsaaLeaf(viewportBox, winBox, true, tableBox),
		"Bug6B: MSAA 100% viewport rejected when UIA already found <table>");
	check(!shouldAcceptMsaaLeaf(winBox, winBox, false, Box{}),
		"Bug6B: MSAA equal to drilledBase window rejected");
	check(shouldAcceptMsaaLeaf(textBox, winBox, true, tableBox),
		"Bug6B: MSAA finer text leaf accepted over coarser UIA container");

	// Scenario 11: Bug 7 — Coarse-jump damping on non-text whitespace hover
	// User slides from textBox to blank space inside rowBox; live 168ms query times out and returns [winBox]
	const auto dampedRow = selectDampedFallback(ladder, textBox, { winBox }, /*coarse*/ true, /*refined*/ false, ptBlankInRow);
	check(dampedRow.applied && !dampedRow.path.empty() && equal(dampedRow.path.front(), rowBox),
		"Bug7: live coarse timeout on row whitespace damps smoothly to <tr> instead of snapping to full window");

	// User slides onto blank space inside tableBox (outside rowBox) -> damps to <table>!
	const auto dampedTable = selectDampedFallback(ladder, textBox, { winBox }, /*coarse*/ true, /*refined*/ false, ptBlankInTable);
	check(dampedTable.applied && !dampedTable.path.empty() && equal(dampedTable.path.front(), tableBox),
		"Bug7: live coarse timeout on table whitespace damps smoothly to <table> instead of snapping to full window");

	// After 80ms dwell refine (refined=true), if truly nothing finer exists, allow full window to settle
	const auto settled = selectDampedFallback(ladder, textBox, { winBox }, /*coarse*/ true, /*refined*/ true, ptBlankInTable);
	check(!settled.applied,
		"Bug7: dwell refine (refined=true) result settles honestly without permanent damping");

	// Cross-window safety: moving into a DIFFERENT window outside refBase does NOT reuse old window's ancestors
	const Box otherWin{ 1920, 0, 3840, 1080 };
	const auto crossWin = selectDampedFallback(ladder, textBox, { otherWin }, /*coarse*/ true, /*refined*/ false, Pt{ 2100, 320 });
	check(!crossWin.applied,
		"Bug7: damping never leaks stale elements across different windows");
}

} // namespace

int main()
{
	testGitHubDomMultiBranchAndWheel();
	std::printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
