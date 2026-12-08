#pragma once
// 候选窗锚点夹取的纯几何部分。Win32 部分（选显示器/取窗口尺寸/日志）
// 在 MoqiTextService.cpp 的 clampCandidateWindowAnchor 包装函数里。
#include <windows.h>

namespace Moqi {

// 把候选窗锚点（输入行左下角）夹取到工作区内：
// - 左/上越界 → 拉回工作区左/上边缘（margin 间距）；
// - 右越界 → 左移到右缘内；宽度超过工作区宽时钉在左缘；
// - 底部放不下整窗 → 优先翻到输入行上方，仍放不下才钉在工作区底部。
// work=目标显示器工作区；textRect=输入行矩形（供"翻上方"用）；
// width/height=候选窗尺寸（0=未知，跳过对应轴的夹取）。
inline void clampCandidateWindowPos(POINT* pos, const RECT& work,
                                    const RECT& textRect, int width,
                                    int height) {
	constexpr int margin = 8;
	if (pos->x < work.left + margin) {
		pos->x = work.left + margin;
	}
	if (width > 0 && pos->x + width > work.right - margin) {
		pos->x = work.right - margin - width;
		if (pos->x < work.left + margin) {
			pos->x = work.left + margin;
		}
	}
	if (pos->y < work.top + margin) {
		pos->y = work.top + margin;
	}
	if (height > 0 && pos->y + height > work.bottom - margin) {
		const int above = textRect.top - margin - height;
		if (above >= work.top + margin) {
			pos->y = above;
		} else {
			pos->y = work.bottom - margin - height;
			if (pos->y < work.top + margin) {
				pos->y = work.top + margin;
			}
		}
	}
}

// 组字 wait 阶段是否允许移动候选窗的纯判定（换行规则）。
// firstTop = 本轮第一个 provisional rect 的 top（实际是上一轮锚点所在行）。
// topChanged = 当前 rect.top != firstTop；这是本轮"可信位置"的唯一行信号。
// 数据：18/18 跳变轮的第一个 top 变化 rect 都与 capture 的 top/left 一致；
// 10/10 正常轮没有 top 变化。
// 兜底只在窗口隐藏时参与：它是"最晚何时显示"，不参与选位置。
enum class CandidateMoveAction {
	Move,
	Skip,
};

struct CandidateMoveDecision {
	CandidateMoveAction action;
	const wchar_t* reason;
};

struct CandidateMoveInput {
	bool imeHostUsesImm;  // 本轮组字开始时焦点窗口有 HIMC（IMM/CUAS 宿主）
	bool fromRealCaret;   // 本帧 rect 来自已校验的真系统插入符
	bool captured;        // 锚点已 capture（第二键）
	bool firstPlacement;  // 窗口新建/重建，或无上一轮锚点
	bool topChanged;      // 出现换行/新行
	bool windowVisible;   // 候选窗当前可见
};

inline CandidateMoveDecision decideCandidateMove(const CandidateMoveInput& in) {
	// 原生 TSF 宿主：保持 fix-v2 之前的"照常 move"路径，不做换行门控。
	if (!in.imeHostUsesImm) {
		return {CandidateMoveAction::Move, L"native-tsf"};
	}
	// 真系统插入符是新鲜且准确的：立即移动，不参与"等可信位置"的门控。
	if (in.fromRealCaret) {
		return {CandidateMoveAction::Move, L"real-caret"};
	}
	if (in.captured) {
		return {CandidateMoveAction::Move, L"anchor-final"};
	}
	if (in.firstPlacement) {
		return {CandidateMoveAction::Move, L"first-placement"};
	}
	if (in.topChanged) {
		return {CandidateMoveAction::Move, L"line-changed"};
	}
	return {CandidateMoveAction::Skip, L"wait-trustworthy"};
}

// 隐藏窗口是否继续 defer 首次 Show。可见窗口不 defer（不隐藏再显示）；
// 真插入符/可信位置（换行/capture/first-placement）也不 defer。
inline bool shouldDeferCandidateShow(bool imeHostUsesImm, bool fromRealCaret,
                                    bool provisional, bool windowVisible,
                                    bool firstPlacement, bool topChanged) {
	if (!imeHostUsesImm) {
		return false;  // 原生 TSF：立即 Show，保持旧行为
	}
	if (fromRealCaret) {
		return false;  // 真插入符：位置已可信，立即 Show
	}
	if (!provisional) {
		return false;
	}
	if (windowVisible) {
		return false;
	}
	if (firstPlacement) {
		return false;
	}
	if (topChanged) {
		return false;
	}
	return true;
}

} // namespace Moqi
