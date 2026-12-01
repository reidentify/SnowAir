#pragma once
// 悬停元素命中链、多分支树下钻与滚轮层级切换（纯逻辑，不依赖 Windows）。
//
// 从 CutMask.cpp 抽离的核心算法，供运行期与 SelfTest / 离线单元测试共用：
//   1) 逆 Z 序受限多分支下钻（walkTreeMultiBranch）：替代"单路最后兄弟 + 0px 等框回溯"，
//      防止在 Chromium/React 重叠兄弟节点（如 GitHub 文件列表）处走死；
//   2) 先裁屏、再按面积严格升序 + 近重复合并的命中链归一化（clipAndNormalizePath）：
//      解决高容器裁屏后产生重复死刻度、以及 1~2px DPI 溢出把父行/父表误删的问题；
//   3) progress 防覆写校验（shouldAcceptProgress）与实时粗跳阻尼（selectDampedFallback）：
//      防止驻留细化中间态把 hoverPath_ 冲成 [整页, 整窗]，以及空白处瞬切全窗来回抽搐；
//   4) 滚轮物理刻度累积（WheelDetentAccumulator）与锁定新父框（applyWheelStep）：
//      高回报率鼠标/触控板逐级平稳缩放，微移不归零。
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace HoverPick {

struct Box {
	long left{ 0 };
	long top{ 0 };
	long right{ 0 };
	long bottom{ 0 };
};

struct Pt {
	long x{ 0 };
	long y{ 0 };
};

constexpr long kContainSlackPx{ 4 };
constexpr long kNearDupEdgeEpsPx{ 2 };
constexpr double kNearDupAreaRatio{ 1.03 };

inline long width(const Box& b) { return b.right > b.left ? (b.right - b.left) : 0; }
inline long height(const Box& b) { return b.bottom > b.top ? (b.bottom - b.top) : 0; }
inline bool valid(const Box& b) { return b.right > b.left && b.bottom > b.top; }

inline int64_t area(const Box& b)
{
	return static_cast<int64_t>(width(b)) * static_cast<int64_t>(height(b));
}

inline bool containsPt(const Box& b, Pt p)
{
	return p.x >= b.left && p.x < b.right && p.y >= b.top && p.y < b.bottom;
}

inline bool equal(const Box& a, const Box& b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

inline bool nearlyEqual(const Box& a, const Box& b, long edgeEps = kNearDupEdgeEpsPx)
{
	auto absDiff = [](long u, long v) -> long { return u >= v ? (u - v) : (v - u); };
	return absDiff(a.left, b.left) <= edgeEps
		&& absDiff(a.top, b.top) <= edgeEps
		&& absDiff(a.right, b.right) <= edgeEps
		&& absDiff(a.bottom, b.bottom) <= edgeEps;
}

inline Box intersect(const Box& a, const Box& b)
{
	Box r{
		(std::max)(a.left, b.left),
		(std::max)(a.top, b.top),
		(std::min)(a.right, b.right),
		(std::min)(a.bottom, b.bottom)
	};
	if (!valid(r)) return Box{};
	return r;
}

// 容差祖先包含判定：允许子元素在行高/亚像素 DPI 缩放下相对父容器溢出数像素（默认 4px），
// 同时要求父容器面积不小于子元素，防止小框靠容差反向"包含"大框。
inline bool containsTolerant(const Box& outer, const Box& inner, long slackPx = kContainSlackPx)
{
	if (!valid(outer) || !valid(inner)) return false;
	if (area(outer) < area(inner)) return false;
	return inner.left >= outer.left - slackPx
		&& inner.top >= outer.top - slackPx
		&& inner.right <= outer.right + slackPx
		&& inner.bottom <= outer.bottom + slackPx;
}

// 整块级大框判定：宽高均达到参考基准的 4/5。
inline bool isPageLevel(const Box& b, const Box& refBase)
{
	if (!valid(b) || !valid(refBase)) return false;
	return width(b) >= width(refBase) * 4 / 5 && height(b) >= height(refBase) * 4 / 5;
}

// 判断两个按面积升序排列的嵌套框是否几乎重合（滚轮拨一格看不出变化）。
inline bool isNearDuplicate(const Box& smaller, const Box& larger,
	long edgeEps = kNearDupEdgeEpsPx, double minAreaRatio = kNearDupAreaRatio)
{
	if (equal(smaller, larger) || nearlyEqual(smaller, larger, edgeEps)) return true;
	const int64_t aSmall = area(smaller);
	const int64_t aLarge = area(larger);
	if (aSmall <= 0 || aLarge <= aSmall) return true;
	return static_cast<double>(aLarge) < static_cast<double>(aSmall) * minAreaRatio;
}

// 超时/预算耗尽绝不能把节点永久标成 failed=true（否则该分支整场截图都被毒化跳过）。
inline bool shouldMarkNodeFailed(bool isTimeout, bool deadlineReached)
{
	return !isTimeout && !deadlineReached;
}

// MSAA 单点命中过滤：禁止 MSAA 命中整页/整窗或更大容器时反过来覆盖已下钻出的更细容器。
inline bool shouldAcceptMsaaLeaf(const Box& msaaLeaf, const Box& drilledBase,
	bool haveDrilled, const Box& drilledLeaf)
{
	if (!valid(msaaLeaf) || width(msaaLeaf) < 4 || height(msaaLeaf) < 4) return false;
	if (valid(drilledBase) && equal(msaaLeaf, drilledBase)) return false;
	if (haveDrilled && valid(drilledLeaf)) {
		if (area(msaaLeaf) >= area(drilledLeaf)) return false;
		if (valid(drilledBase) && isPageLevel(msaaLeaf, drilledBase) && !isPageLevel(drilledLeaf, drilledBase))
			return false;
	}
	return true;
}

// 合并叶子节点、MSAA 祖先、UIA 下钻祖先、RawView 补全祖先与基窗口矩形。
// 先将越出宿主窗口的 DOM/MSAA 容器裁进 baseBounds（避免长文档向下穿出浏览器底边盖到任务栏），
// 再仅保留容差包含叶子节点的祖先，确保滚轮阶梯连续不断链。
inline std::vector<Box> mergeLeafAndAncestors(
	const Box& leaf,
	const std::vector<Box>& leafAncestors,
	const std::vector<Box>& drilledAncestors,
	const std::vector<Box>& rawAncestors,
	const Box& baseBounds,
	long slackPx = kContainSlackPx)
{
	std::vector<Box> out;
	const Box clippedLeaf = valid(baseBounds) ? intersect(leaf, baseBounds) : leaf;
	if (!valid(clippedLeaf)) return out;
	out.push_back(clippedLeaf);

	auto appendList = [&](const std::vector<Box>& list) {
		for (const Box& raw : list) {
			const Box cand = valid(baseBounds) ? intersect(raw, baseBounds) : raw;
			if (!valid(cand)) continue;
			if (!containsTolerant(cand, clippedLeaf, slackPx)) continue;
			out.push_back(cand);
		}
	};
	appendList(leafAncestors);
	appendList(drilledAncestors);
	appendList(rawAncestors);
	if (valid(baseBounds) && containsTolerant(baseBounds, clippedLeaf, slackPx))
		out.push_back(baseBounds);
	return out;
}

// 先裁到可见屏幕/窗口范围，再按面积严格升序重排，并合并精确重复与近重复层级。
// 这样高出屏幕的长容器裁屏后不会在滚轮里留下多个死刻度，每一格都能明显放大一级。
inline std::vector<Box> clipAndNormalizePath(
	const std::vector<Box>& rawPath,
	const Box& clipBounds,
	Pt pt,
	long slackPx = kContainSlackPx,
	long edgeEps = kNearDupEdgeEpsPx,
	double minAreaRatio = kNearDupAreaRatio)
{
	struct IndexedBox {
		Box box;
		int64_t areaVal;
		size_t order;
	};
	std::vector<IndexedBox> candidates;
	candidates.reserve(rawPath.size());

	for (size_t i = 0; i < rawPath.size(); ++i) {
		Box c = valid(clipBounds) ? intersect(rawPath[i], clipBounds) : rawPath[i];
		if (!valid(c) || width(c) < 2 || height(c) < 2) continue;
		if (!containsPt(c, pt)) continue;
		candidates.push_back(IndexedBox{ c, area(c), i });
	}
	if (candidates.empty()) return {};

	std::stable_sort(candidates.begin(), candidates.end(),
		[](const IndexedBox& a, const IndexedBox& b) {
			if (a.areaVal != b.areaVal) return a.areaVal < b.areaVal;
			return a.order < b.order;
		});

	std::vector<Box> out;
	out.reserve(candidates.size());
	out.push_back(candidates.front().box);
	for (size_t i = 1; i < candidates.size(); ++i) {
		const Box& cand = candidates[i].box;
		if (!containsTolerant(cand, out.back(), slackPx)) continue;
		if (isNearDuplicate(out.back(), cand, edgeEps, minAreaRatio)) continue;
		out.push_back(cand);
	}
	return out;
}

// 细化 progress 回调校验：必须在清空/覆盖 hoverPath_ 之前调用！
// 只有真正比当前高亮框更小时才允许接管，防止驻留细化初期的 [整页, 整窗] 破坏现有滚轮链。
inline bool shouldAcceptProgress(const Box& currentTarget, const std::vector<Box>& progressPath)
{
	if (progressPath.empty() || !valid(progressPath.front())) return false;
	if (!valid(currentTarget)) return true;
	return area(progressPath.front()) < area(currentTarget);
}

// 实时悬停粗跳阻尼：
// 当非驻留（refine=false）查询因 168ms 超时或空白处退回整页/整窗（coarse=true）时，
// 若既有 hoverPath_ 里仍有包含当前光标的非整页父容器（如刚从文件名滑到同一行 <tr>/<table> 空白），
// 优先平滑退到该内层父容器并等待驻留细化确认，避免瞬间弹成全窗口来回抽搐。
struct DampedFallback {
	bool applied{ false };
	std::vector<Box> path;
};

inline DampedFallback selectDampedFallback(
	const std::vector<Box>& prevPath,
	const Box& prevTarget,
	const std::vector<Box>& incomingPath,
	bool incomingCoarse,
	bool incomingRefined,
	Pt cursorPt)
{
	DampedFallback res;
	if (incomingRefined || !incomingCoarse) return res;
	if (prevPath.empty() || !valid(prevTarget) || incomingPath.empty()) return res;

	const Box& incomingFront = incomingPath.front();
	const Box& refBase = incomingPath.back();
	if (!valid(incomingFront) || !valid(refBase)) return res;

	// 只有新结果退化为更大且接近整页/整窗的粗框时才启用阻尼
	if (!isPageLevel(incomingFront, refBase) && !equal(incomingFront, refBase)) return res;
	if (area(incomingFront) <= area(prevTarget)) return res;

	// 在旧链路中找包含光标的最小非整页祖先
	for (size_t i = 0; i < prevPath.size(); ++i) {
		const Box& anc = prevPath[i];
		if (!valid(anc) || !containsPt(anc, cursorPt)) continue;
		if (isPageLevel(anc, refBase) || equal(anc, refBase)) continue;
		if (area(anc) >= area(incomingFront)) continue;
		// 必须与新查询仍在同一顶层窗口范围内（防止跨窗残留旧框）
		if (!containsTolerant(refBase, anc, kContainSlackPx)) continue;

		res.applied = true;
		res.path.assign(prevPath.begin() + static_cast<std::ptrdiff_t>(i), prevPath.end());
		if (!equal(res.path.back(), refBase) && containsTolerant(refBase, res.path.back(), kContainSlackPx))
			res.path.push_back(refBase);
		return res;
	}
	return res;
}

// 滚轮层级步进结果：
// 无论放大还是缩小，都锁定「新选中的目标框 path[next]」，而不是刚离开的极小旧子框，
// 防止滚轮切换后手指在父容器内微移几像素就把层级归零。
struct WheelStepResult {
	bool changed{ false };
	int nextLevel{ 0 };
	Box target{};
	Box lockRect{};
};

inline WheelStepResult applyWheelStep(const std::vector<Box>& path, int currentLevel, int dir)
{
	WheelStepResult res;
	if (path.size() < 2 || dir == 0) return res;
	int level = currentLevel;
	if (level < 0) level = 0;
	if (level >= static_cast<int>(path.size())) level = static_cast<int>(path.size()) - 1;
	const int next = (std::max)(0, (std::min)(static_cast<int>(path.size()) - 1, level + (dir > 0 ? 1 : -1)));
	if (next == level) return res;
	res.changed = true;
	res.nextLevel = next;
	res.target = path[static_cast<size_t>(next)];
	res.lockRect = path[static_cast<size_t>(next)];
	return res;
}

// 滚轮物理刻度累积器：
// 标准鼠标一格 space = ±60 * dpi；高回报率鼠标 / 精密触控板会连续发大量小增量事件。
// 累积满一个物理刻度再步进 1 级，反向或停顿超过 resetGapMs 自动清零，避免一拨滚轮直接冲顶。
class WheelDetentAccumulator {
public:
	void reset()
	{
		accum_ = 0.f;
		lastMs_ = 0;
	}

	int feed(float delta, float threshold, uint64_t nowMs, uint64_t resetGapMs = 250)
	{
		if (delta == 0.f || threshold <= 0.f) return 0;
		if (lastMs_ > 0 && nowMs > lastMs_ && (nowMs - lastMs_) > resetGapMs)
			accum_ = 0.f;
		if ((accum_ > 0.f && delta < 0.f) || (accum_ < 0.f && delta > 0.f))
			accum_ = 0.f;
		lastMs_ = nowMs;
		accum_ += delta;

		int steps = 0;
		while (std::fabs(accum_) >= threshold) {
			const int sign = accum_ > 0.f ? 1 : -1;
			steps += sign;
			accum_ -= static_cast<float>(sign) * threshold;
			// 单次高频事件最多步进 1 级，防止惯性飞轮瞬间跳过所有中间容器
			if (steps >= 1 || steps <= -1) {
				const float cap = threshold * 0.5f;
				if (accum_ > cap) accum_ = cap;
				if (accum_ < -cap) accum_ = -cap;
				break;
			}
		}
		return steps;
	}

private:
	float accum_{ 0.f };
	uint64_t lastMs_{ 0 };
};

// 受限逆 Z 序多分支树下钻：
// 替代原版"每层只走最后一个含点兄弟 + 仅 0px 等框 Pane/Group 回溯"的脆弱逻辑。
// 在任意重叠兄弟树中按绘制逆序探索至多 maxBranchesPerNode 个含点分支，持续记录面积最小的命中节点，
// 保证遇到 React/Chromium 透明包裹层、吸顶栏或同级兄弟遮挡时仍能穿透找到目标元素。
enum class ExpandStatus { Ok, Pending, Failed };

struct WalkConfig {
	int maxSteps{ 120 };
	int maxDepth{ 64 };
	int maxBranchesPerNode{ 6 };
	int maxTotalBacktracks{ 16 };
};

struct WalkOutcome {
	int bestNode{ 0 };
	bool pending{ false };
	int stepsUsed{ 0 };
	int backtracksUsed{ 0 };
};

template <typename ExpandFn, typename ChildrenFn, typename RectFn, typename AbortFn, typename ProgressFn>
WalkOutcome walkTreeMultiBranch(
	int rootNode,
	Pt pt,
	const WalkConfig& cfg,
	ExpandFn&& expandFn,
	ChildrenFn&& childrenFn,
	RectFn&& rectFn,
	AbortFn&& abortFn,
	ProgressFn&& onBetterNode)
{
	WalkOutcome out;
	out.bestNode = rootNode;
	const Box rootBox = rectFn(rootNode);
	int64_t bestArea = valid(rootBox) ? area(rootBox) : INT64_MAX;
	int bestDepth = 0;

	struct Frame {
		int node{ 0 };
		int depth{ 0 };
		Box box{};
		std::vector<int> candidates; // 按逆 Z 序排列的含点子节点
		size_t nextIdx{ 0 };
		bool initialized{ false };
		bool childHitForeground{ false }; // 更高 Z 序兄弟已命中真实前景控件时停止穿透到下层兄弟
	};

	std::vector<Frame> stack;
	stack.reserve(static_cast<size_t>((std::min)(cfg.maxDepth, 64)));
	stack.push_back(Frame{ rootNode, 0, rootBox, {}, 0, false, false });

	auto popFrame = [&]() {
		const Frame finished = std::move(stack.back());
		stack.pop_back();
		if (stack.empty()) return;
		Frame& parent = stack.back();
		// 判断刚结束的高 Z 序兄弟是否算"真实前景命中"：
		//   1) 它内部进一步钻出了真实子控件（finished.childHitForeground）；
		//   2) 或它本身是紧凑叶子（面积明显小于父容器 50%，如浮在卡片上的关闭按钮/徽标）。
		// 相反，若它只是与父容器面积相近（>=50%）且内部无含点子节点的空包裹层，则允许回溯到更早兄弟。
		const int64_t pArea = area(parent.box);
		const int64_t cArea = area(finished.box);
		const bool compactLeaf = (pArea > 0 && cArea > 0 && cArea * 2 < pArea);
		if (finished.childHitForeground || compactLeaf)
			parent.childHitForeground = true;
	};

	while (!stack.empty() && out.stepsUsed < cfg.maxSteps) {
		if (abortFn()) {
			out.pending = true;
			break;
		}
		Frame& f = stack.back();
		if (!f.initialized) {
			f.initialized = true;
			++out.stepsUsed;

			const Box curBox = rectFn(f.node);
			f.box = curBox;
			if (valid(curBox) && containsPt(curBox, pt)) {
				const int64_t curArea = area(curBox);
				if (curArea < bestArea || (curArea == bestArea && f.depth > bestDepth)) {
					bestArea = curArea;
					bestDepth = f.depth;
					out.bestNode = f.node;
					onBetterNode(out.bestNode);
				}
			}

			if (f.depth >= cfg.maxDepth) {
				popFrame();
				continue;
			}

			const ExpandStatus st = expandFn(f.node);
			if (st == ExpandStatus::Pending) {
				out.pending = true;
				break;
			}
			if (st == ExpandStatus::Failed) {
				popFrame();
				continue;
			}

			const auto& kids = childrenFn(f.node);
			for (int i = static_cast<int>(kids.size()) - 1; i >= 0; --i) {
				const int ci = kids[static_cast<size_t>(i)];
				const Box cr = rectFn(ci);
				if (valid(cr) && containsPt(cr, pt)) {
					f.candidates.push_back(ci);
					if (static_cast<int>(f.candidates.size()) >= cfg.maxBranchesPerNode)
						break;
				}
			}
		}

		if (f.nextIdx < f.candidates.size()) {
			const bool isFallbackBranch = (f.nextIdx > 0);
			if (isFallbackBranch) {
				// 高 Z 序前景控件已命中真实元素，禁止穿透到背后被遮挡的同级容器
				if (f.childHitForeground || out.backtracksUsed >= cfg.maxTotalBacktracks) {
					popFrame();
					continue;
				}
				++out.backtracksUsed;
			}
			const int nextNode = f.candidates[f.nextIdx++];
			const int nextDepth = f.depth + 1;
			stack.push_back(Frame{ nextNode, nextDepth, rectFn(nextNode), {}, 0, false, false });
		}
		else {
			popFrame();
		}
	}

	return out;
}

} // namespace HoverPick
