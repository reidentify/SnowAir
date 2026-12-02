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

// 冻结桌面的 BGRA 像素视图（屏幕坐标系，只读），用于补全 Chromium/Shadow DOM 中
// 被 AXTree 剪枝掉的无语义居中卡片容器（如 chrome://downloads、GitHub Releases 卡片）。
struct BgFrameView {
	const uint8_t* bgra{ nullptr }; // top-down 32bpp BGRA
	int width{ 0 };
	int height{ 0 };
	int stride{ 0 };                // bytes per row (>= width * 4)
	long originX{ 0 };              // 像素 (0,0) 对应的屏幕坐标 X
	long originY{ 0 };              // 像素 (0,0) 对应的屏幕坐标 Y

	bool valid() const
	{
		return bgra != nullptr && width > 0 && height > 0 && stride >= width * 4;
	}
};

// 从单个宽容器内基于"左右一致留白 + 空白隔离带/卡片边缘特征"反推居中卡片盒：
//   - 采样左右各内缩 1~4px 的列，避开 1px 浏览器窗口外框；
//   - 仅当左右留白均高度纯色（>=90%）且两色一致（<=6），且左右各裁出 >=20px、
//     内容宽落在 [60px, 90%容器宽] 时才触发，绝不误裁左对齐侧栏或普通异色布局；
//   - 同时检查内容左右 3px 边带（捕获 1px 卡片边框，避免把带边框的 GitHub 卡片在文字空行处切碎）；
//   - 若光标所在块与上方标题/面包屑之间有 >=4px 纯底色空白带，且该块顶/底边缘有 >=45% 非底色像素
//     （实心卡片底色或横向 1px 卡片边框），额外注入更精确的纯卡片层级。
inline std::vector<Box> probeVisualCardBoxes(
	const BgFrameView& frame,
	const Box& container,
	Pt cursorPt)
{
	std::vector<Box> out;
	if (!frame.valid() || !valid(container) || !containsPt(container, cursorPt)) return out;

	const long x0 = (std::max)(0L, container.left - frame.originX);
	const long y0 = (std::max)(0L, container.top - frame.originY);
	const long x1 = (std::min)(static_cast<long>(frame.width), container.right - frame.originX);
	const long y1 = (std::min)(static_cast<long>(frame.height), container.bottom - frame.originY);
	const long w = x1 - x0;
	const long h = y1 - y0;
	const long cx = cursorPt.x - frame.originX;
	const long cy = cursorPt.y - frame.originY;
	if (w < 180 || h < 24 || cx < x0 || cx >= x1 || cy < y0 || cy >= y1) return out;

	struct Rgb { uint8_t b{ 0 }, g{ 0 }, r{ 0 }; };
	auto pixelAt = [&](long px, long py) -> Rgb {
		const uint8_t* p = frame.bgra + static_cast<size_t>(py) * static_cast<size_t>(frame.stride)
			+ static_cast<size_t>(px) * 4u;
		return Rgb{ p[0], p[1], p[2] };
	};
	auto colorDiff = [](Rgb a, Rgb b) -> int {
		const int db = a.b > b.b ? (a.b - b.b) : (b.b - a.b);
		const int dg = a.g > b.g ? (a.g - b.g) : (b.g - a.g);
		const int dr = a.r > b.r ? (a.r - b.r) : (b.r - a.r);
		return (std::max)(db, (std::max)(dg, dr));
	};

	constexpr int kTol = 6;
	const long inset = (std::max)(1L, (std::min)(4L, w / 16));
	const long lxSamp = x0 + inset;
	const long rxSamp = x1 - 1 - inset;
	const long stepY = (std::max)(1L, h / 64);

	std::vector<long> ys;
	ys.reserve(68);
	for (long y = y0; y < y1; y += stepY) ys.push_back(y);
	if (ys.empty()) return out;

	auto colMedian = [&](long x) -> Rgb {
		std::vector<uint8_t> bs, gs, rs;
		bs.reserve(ys.size());
		gs.reserve(ys.size());
		rs.reserve(ys.size());
		for (long y : ys) {
			const Rgb c = pixelAt(x, y);
			bs.push_back(c.b);
			gs.push_back(c.g);
			rs.push_back(c.r);
		}
		const size_t mid = ys.size() / 2;
		std::nth_element(bs.begin(), bs.begin() + static_cast<std::ptrdiff_t>(mid), bs.end());
		std::nth_element(gs.begin(), gs.begin() + static_cast<std::ptrdiff_t>(mid), gs.end());
		std::nth_element(rs.begin(), rs.begin() + static_cast<std::ptrdiff_t>(mid), rs.end());
		return Rgb{ bs[mid], gs[mid], rs[mid] };
	};

	bool hasSideMargins = false;
	Rgb bgL{}, bgR{};
	long trimL = x0;
	long trimR = x1;
	long innerW = w;

	auto colUniformCount = [&](long x, Rgb bg) -> size_t {
		size_t ok = 0;
		for (long y : ys) {
			if (colorDiff(pixelAt(x, y), bg) <= kTol) ++ok;
		}
		return ok;
	};

	const Rgb candBgL = colMedian(lxSamp);
	const Rgb candBgR = colMedian(rxSamp);
	if (colorDiff(candBgL, candBgR) <= kTol) {
		if (colUniformCount(lxSamp, candBgL) * 10 >= ys.size() * 9
			&& colUniformCount(rxSamp, candBgR) * 10 >= ys.size() * 9) {
			long tL = lxSamp;
			for (long x = lxSamp; x < x1; ++x) {
				size_t diff = 0;
				for (long y : ys) {
					if (colorDiff(pixelAt(x, y), candBgL) > kTol) ++diff;
				}
				if (diff * 100 > ys.size() * 3) {
					tL = x;
					break;
				}
			}
			long tRInc = rxSamp;
			for (long x = rxSamp; x >= x0; --x) {
				size_t diff = 0;
				for (long y : ys) {
					if (colorDiff(pixelAt(x, y), candBgR) > kTol) ++diff;
				}
				if (diff * 100 > ys.size() * 3) {
					tRInc = x;
					break;
				}
			}
			long tR = tRInc + 1;
			if ((tL - x0) >= 20 && (x1 - tR) >= 20 && (tR - tL) >= 60 && (tR - tL) * 10 <= w * 9) {
				// 像素级向外微调左右边界：防止窄标题（如长列表顶部仅 20px 高的"今天"）被粗采样列裁掉 1~2px
				auto colHasInkExact = [&](long x, Rgb bg) -> bool {
					int hits = 0;
					for (long y = y0; y < y1; ++y) {
						if (colorDiff(pixelAt(x, y), bg) > kTol) {
							if (++hits >= 2) return true;
						}
					}
					return false;
				};
				const long minTrimL = x0 + inset + 1;
				const long maxTrimR = x1 - inset - 1;
				for (int step = 0; step < 32 && tL > minTrimL; ++step) {
					if (!colHasInkExact(tL - 1, candBgL)) break;
					--tL;
				}
				for (int step = 0; step < 32 && tR < maxTrimR; ++step) {
					if (!colHasInkExact(tR, candBgR)) break;
					++tR;
				}
				if ((tL - x0) >= 20 && (x1 - tR) >= 20 && (tR - tL) >= 60 && (tR - tL) * 10 <= w * 9) {
					hasSideMargins = true;
					bgL = candBgL;
					bgR = candBgR;
					trimL = tL;
					trimR = tR;
					innerW = trimR - trimL;
				}
			}
		}
	}

	// 兜底：若容器本身已居中/窄窗（左右留白 < 20px，如 1022px 宽的 <downloads-item>），
	// 检查顶部右侧是否存在纯色页底带；若存在，则仍允许 Pass 2 沿纯底空白带把「纯卡片」从上方窄标题里分离出来。
	if (!hasSideMargins) {
		const long probeX0 = x0 + w / 2;
		const long probeX1 = x1 - inset;
		const long probeY = (std::min)(y1 - 1, y0 + 2);
		if (probeX1 - probeX0 < 40 || h < 60) return out;
		const long pStep = (std::max)(1L, (probeX1 - probeX0) / 32);
		std::vector<uint8_t> bs, gs, rs;
		for (long x = probeX0; x < probeX1; x += pStep) {
			const Rgb c = pixelAt(x, probeY);
			bs.push_back(c.b); gs.push_back(c.g); rs.push_back(c.r);
		}
		if (bs.size() < 8) return out;
		const size_t mid = bs.size() / 2;
		std::nth_element(bs.begin(), bs.begin() + static_cast<std::ptrdiff_t>(mid), bs.end());
		std::nth_element(gs.begin(), gs.begin() + static_cast<std::ptrdiff_t>(mid), gs.end());
		std::nth_element(rs.begin(), rs.begin() + static_cast<std::ptrdiff_t>(mid), rs.end());
		const Rgb candTop{ bs[mid], gs[mid], rs[mid] };
		size_t uniformTop = 0, totalTop = 0;
		for (long x = probeX0; x < probeX1; x += pStep) {
			++totalTop;
			if (colorDiff(pixelAt(x, probeY), candTop) <= kTol) ++uniformTop;
		}
		if (uniformTop * 20 < totalTop * 19) return out; // 顶部右半须 >=95% 纯底色
		bgL = bgR = candTop;
		trimL = x0;
		trimR = x1;
		innerW = w;
	}

	if (cx < trimL || cx >= trimR) return out;

	const long stepX = (std::max)(1L, innerW / 64);
	std::vector<long> xs;
	xs.reserve(68);
	for (long x = trimL; x < trimR; x += stepX) xs.push_back(x);
	if (xs.empty()) return out;

	// 精确逐像素判空：一行内只要有 >=2 个非底色像素（或左右 3px 边带有 1px 卡片边框），就绝不当作空行。
	// 彻底避免宽卡片（如 1022px）顶部的窄标题（"今天"仅 42px 宽、上部笔画仅 0.4%~1.3%）被比例阈值腰斩。
	auto rowHasInkExactRange = [&](long y, long rx0, long rx1) -> bool {
		const long le = (std::min)(rx1, rx0 + 3);
		const long rs = (std::max)(rx0, rx1 - 3);
		for (long x = rx0; x < le; ++x) {
			if (colorDiff(pixelAt(x, y), bgL) > kTol) return true;
		}
		for (long x = rs; x < rx1; ++x) {
			if (colorDiff(pixelAt(x, y), bgR) > kTol) return true;
		}
		int hits = 0;
		for (long x = rx0; x < rx1; ++x) {
			if (colorDiff(pixelAt(x, y), bgL) > kTol) {
				if (++hits >= 2) return true;
			}
		}
		return false;
	};
	auto rowHasInkExact = [&](long y) -> bool {
		return rowHasInkExactRange(y, trimL, trimR);
	};
	auto rowDenseRatio = [&](long y) -> float {
		size_t diff = 0;
		for (long x : xs) {
			if (colorDiff(pixelAt(x, y), bgL) > kTol) ++diff;
		}
		return static_cast<float>(diff) / static_cast<float>(xs.size());
	};

	std::vector<uint8_t> rowInk(static_cast<size_t>(h), 0);
	for (long i = 0; i < h; ++i) {
		rowInk[static_cast<size_t>(i)] = rowHasInkExact(y0 + i) ? 1u : 0u;
	}
	auto isBlankRow = [&](long i) -> bool {
		return rowInk[static_cast<size_t>(i)] == 0;
	};

	long top1 = 0;
	while (top1 < h && isBlankRow(top1)) ++top1;
	long bot1 = h;
	while (bot1 > top1 && isBlankRow(bot1 - 1)) --bot1;
	const long cyOff = cy - y0;

	// Pass 1：仅在左右存在居中留白时发射「标题 + 卡片」整体框。
	// 若顶边不是实心卡片/横框线（rowDenseRatio < 45%，即上方是漂浮在页底的"今天"之类窄标题），
	// 为其保留干净对称的纯页底呼吸留白（仅在已验证纯底色区域内），避免文字死贴 (0,0) 在开启圆角截图时被圆弧削掉！
	if (hasSideMargins && bot1 - top1 >= 20 && cyOff >= top1 && cyOff < bot1) {
		bool pass1TopDense = false;
		for (long i = top1; i < (std::min)(bot1, top1 + 4); ++i) {
			if (rowDenseRatio(y0 + i) >= 0.45f) { pass1TopDense = true; break; }
		}
		long pL = trimL;
		long pR = trimR;
		long pTop = y0 + top1;
		long pBot = y0 + bot1;

		if (!pass1TopDense) {
			constexpr long kDesiredPad = 20;
			constexpr long kMaxPad = 24;
			constexpr long kSafeGap = 6;

			// 1) 上留白：优先用容器内已有的纯空白 top1；若容器贴着标题起算（如 CSS margin-top），
			//    仅向上借用帧内紧邻的纯页底空白行（碰到任何异色/工具栏立刻留 6px 安全间距停住）。
			long padTop = (std::min)(top1, kMaxPad);
			if (padTop < kDesiredPad && y0 > 0) {
				long blankAbove = 0;
				bool hitInk = false;
				const long maxScan = (std::min)(y0, kDesiredPad + kSafeGap + 4);
				for (long d = 1; d <= maxScan; ++d) {
					if (rowHasInkExact(y0 - d)) { hitInk = true; break; }
					++blankAbove;
				}
				const long usable = hitInk ? (std::max)(0L, blankAbove - kSafeGap) : blankAbove;
				padTop += (std::min)(usable, kDesiredPad - padTop);
			}
			pTop = y0 + top1 - padTop;

			// 2) 左右对称纯页底留白：保护左上角"今"字远离圆角弧线，同时不把宽度撑回整行（<=90%）
			const long wantSide = (std::min)(kMaxPad, (std::max)(padTop, 16L));
			auto colBlankInBand = [&](long x, Rgb bg) -> bool {
				for (long y = pTop; y < pBot; ++y) {
					if (colorDiff(pixelAt(x, y), bg) > kTol) return false;
				}
				return true;
			};
			long availL = 0;
			for (long d = 1; d <= wantSide && (trimL - d) > (x0 + inset); ++d) {
				if (!colBlankInBand(trimL - d, bgL)) break;
				++availL;
			}
			long availR = 0;
			for (long d = 0; d < wantSide && (trimR + d) < (x1 - inset); ++d) {
				if (!colBlankInBand(trimR + d, bgR)) break;
				++availR;
			}
			long padSide = (std::min)(wantSide, (std::min)(availL, availR));
			const long maxSideByWidth = (w * 9 / 10 - innerW) / 2;
			if (maxSideByWidth < padSide) padSide = (std::max)(0L, maxSideByWidth);
			pL = trimL - padSide;
			pR = trimR + padSide;

			// 3) 下留白：优先用容器内已有纯空白；不足时仅向下借用至下一卡片前保留 >=6px 间距
			const long insideBot = h - bot1;
			long padBot = (std::min)(insideBot, padSide);
			if (padBot < (std::min)(padSide, 14L) && y1 < frame.height) {
				const long wantBot = (std::min)(padSide, 14L);
				long blankBelow = 0;
				bool hitInk = false;
				const long maxScan = (std::min)(static_cast<long>(frame.height) - y1, wantBot + kSafeGap + 4);
				for (long d = 0; d < maxScan; ++d) {
					if (rowHasInkExactRange(y1 + d, pL, pR)) { hitInk = true; break; }
					++blankBelow;
				}
				const long usable = hitInk ? (std::max)(0L, blankBelow - kSafeGap) : blankBelow;
				padBot += (std::min)(usable, wantBot - padBot);
			}
			pBot = y0 + bot1 + padBot;
		}

		out.push_back(Box{
			pL + frame.originX,
			pTop + frame.originY,
			pR + frame.originX,
			pBot + frame.originY
		});
	}

	// Pass 2：沿 >=4px 纯底色空白带切出纯卡片本体（需有实心面或横向边框特征 >=45%）。
	// 贴合卡片自身边缘（0px 额外留白），不含上方漂浮标题（如"今天"），无论直角或圆角截图都干干净净。
	if (cyOff >= top1 && cyOff < bot1) {
		long cTop = top1;
		long blank = 0;
		for (long i = cyOff; i >= top1; --i) {
			if (isBlankRow(i)) {
				++blank;
				if (blank >= 4) {
					cTop = i + blank;
					break;
				}
			}
			else {
				blank = 0;
			}
		}

		long cBot = bot1;
		blank = 0;
		for (long i = cyOff; i < bot1; ++i) {
			if (isBlankRow(i)) {
				++blank;
				if (blank >= 4) {
					cBot = i - blank + 1;
					break;
				}
			}
			else {
				blank = 0;
			}
		}

		while (cTop < cBot && isBlankRow(cTop)) ++cTop;
		while (cBot > cTop && isBlankRow(cBot - 1)) --cBot;

		bool topDense = false;
		for (long i = cTop; i < (std::min)(cBot, cTop + 4); ++i) {
			if (rowDenseRatio(y0 + i) >= 0.45f) { topDense = true; break; }
		}
		bool botDense = false;
		for (long i = (std::max)(cTop, cBot - 4); i < cBot; ++i) {
			if (rowDenseRatio(y0 + i) >= 0.45f) { botDense = true; break; }
		}

		if ((topDense || botDense) && (cBot - cTop) >= 20
			&& (cTop > top1 + 4 || cBot < bot1 - 4)
			&& cyOff >= cTop && cyOff < cBot) {
			out.push_back(Box{
				trimL + frame.originX,
				y0 + cTop + frame.originY,
				trimR + frame.originX,
				y0 + cBot + frame.originY
			});
		}
	}

	return out;
}

// 将视觉反推的居中卡片层级注入原始命中链（调用方随后走 clipAndNormalizePath 排序与去重）。
// 按面积从小到大探测至多 6 个互不近似的宽容器，一旦成功补出居中卡片即停，兼顾精度与零开销。
inline std::vector<Box> enrichPathWithVisualCards(
	const std::vector<Box>& rawPath,
	const BgFrameView& frame,
	Pt cursorPt)
{
	std::vector<Box> out = rawPath;
	if (!frame.valid() || rawPath.empty()) return out;

	std::vector<Box> wideCands;
	wideCands.reserve(rawPath.size());
	for (const Box& b : rawPath) {
		if (!valid(b) || width(b) < 180 || height(b) < 24 || !containsPt(b, cursorPt)) continue;
		wideCands.push_back(b);
	}
	if (wideCands.empty()) return out;

	std::stable_sort(wideCands.begin(), wideCands.end(), [](const Box& a, const Box& b) {
		return area(a) < area(b);
	});

	std::vector<Box> probed;
	for (const Box& cand : wideCands) {
		bool dup = false;
		for (const Box& prev : probed) {
			if (nearlyEqual(prev, cand, 4)) { dup = true; break; }
		}
		if (dup) continue;
		probed.push_back(cand);
		const std::vector<Box> cards = probeVisualCardBoxes(frame, cand, cursorPt);
		if (!cards.empty()) {
			out.insert(out.end(), cards.begin(), cards.end());
			break;
		}
		if (probed.size() >= 6) break;
	}

	return out;
}

} // namespace HoverPick

