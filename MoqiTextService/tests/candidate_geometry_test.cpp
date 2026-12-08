// candidate_geometry_test —— 候选窗几何纯函数回归：
//   1) InputRectScore（libIME2）：CUAS 幽灵点判废、前景窗内外加减分、
//      左上角小标记罚分、selection 先手；
//   2) CandidateClamp（MoqiTextService）：工作区四边夹取、右缘左移、
//      底部放不下翻到输入行上方、翻不了钉底。
// 这两层直接决定候选框钉在哪（候选框定位 saga 十二轮的终态逻辑），
// 行为逐字节锁定，防回归。
#include <windows.h>

#include <cstdio>
#include <string>

#include "../CandidateClamp.h"
#include <libIME2/src/InputRectScore.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool ok, const char* name) {
  if (ok) {
    ++g_pass;
    std::printf("PASS %s\n", name);
  } else {
    ++g_fail;
    std::printf("FAIL %s\n", name);
  }
}

static RECT makeRect(int l, int t, int r, int b) {
  RECT rc{l, t, r, b};
  return rc;
}

int main() {
  using Ime::inputRectScore;

  // ---- inputRectScore ----
  const RECT foreground = makeRect(100, 100, 1000, 800);
  const RECT inside = makeRect(500, 500, 540, 520);  // 前景窗内，正常锚点
  check(inputRectScore(inside, &foreground, false) > 0,
        "score: normal anchor inside foreground is positive");
  check(inputRectScore(inside, &foreground, true) ==
            inputRectScore(inside, &foreground, false) + 1,
        "score: selection anchor gets +1 over composition");

  // CUAS 幽灵点：高度 ≤1px 直接判废，前景窗内奖励不得翻正（10-27 实测
  // wezterm 全屏 (1913,931,1914,931) 钉死屏幕右下的事故锚）。
  const RECT ghost = makeRect(1913, 931, 1914, 931);  // 高 0
  check(inputRectScore(ghost, &foreground, false) == -1000,
        "score: zero-height ghost rect is -1000");
  const RECT ghostInside = makeRect(500, 500, 501, 500);  // 在前景窗内但高 0
  check(inputRectScore(ghostInside, &foreground, true) == -1000,
        "score: inside-foreground does not revive ghost rect");
  const RECT thin = makeRect(500, 500, 540, 501);  // 高 1px
  check(inputRectScore(thin, &foreground, false) == -1000,
        "score: 1px-height rect is -1000");

  // 前景窗外罚分
  const RECT outside = makeRect(2000, 900, 2040, 920);
  check(inputRectScore(outside, &foreground, false) < 0,
        "score: anchor outside foreground is negative");

  // 宽 0（纯插入符列）与矮行罚分
  const RECT caretColumn = makeRect(500, 500, 500, 520);
  check(inputRectScore(caretColumn, &foreground, false) ==
            inputRectScore(inside, &foreground, false) - 10,
        "score: zero-width caret column -10 vs same-sized line");
  const RECT shortLine = makeRect(500, 500, 540, 506);  // 高 6 < 8
  check(inputRectScore(shortLine, &foreground, false) ==
            inputRectScore(inside, &foreground, false) - 10,
        "score: sub-8px height -10");

  // 负宽（废坐标）重罚（该矩形仍在前景窗内：+40 也不敌 -100）
  const RECT negative = makeRect(540, 500, 500, 520);
  check(inputRectScore(negative, &foreground, false) ==
            inputRectScore(inside, &foreground, false) - 100,
        "score: negative width heavily penalized");

  // 前景窗左上角小标记（宽 ≤4、高 ≤48、距左上角 ≤48px）：-80
  const RECT topLeftMarker = makeRect(104, 104, 106, 120);
  check(inputRectScore(topLeftMarker, &foreground, false) <=
            inputRectScore(inside, &foreground, false) - 80,
        "score: tiny top-left marker penalized");
  // 宽 5 的不算小标记
  const RECT wideMarker = makeRect(104, 104, 110, 120);
  check(inputRectScore(wideMarker, &foreground, false) ==
            inputRectScore(inside, &foreground, false),
        "score: width-5 rect is not a top-left marker");
  // 边界值：宽恰好 4、距左上角恰好 48、高恰好 48——三条件同时压线仍算
  // 小标记（把任一 <= 收紧成 < 都会让本断言变红，防止阈值被悄悄改掉）。
  const RECT markerAtBounds = makeRect(148, 148, 152, 196);
  check(inputRectScore(markerAtBounds, &foreground, false) ==
            inputRectScore(inside, &foreground, false) - 80,
        "score: width-4/dist-48/height-48 rect is still a top-left marker");

  // 无前景窗矩形：几何罚分仍在
  check(inputRectScore(inside, nullptr, false) == 0,
        "score: no foreground rect, normal anchor = 0");
  check(inputRectScore(caretColumn, nullptr, false) == -10,
        "score: no foreground rect, zero-width -10");

  // ---- clampCandidateWindowPos ----
  const RECT work = makeRect(0, 0, 1920, 1040);
  const RECT line = makeRect(1000, 1000, 1060, 1020);  // 输入行在屏下方

  // 常规：锚点合法不动（整窗完全放得下）
  POINT pos{500, 500};
  Moqi::clampCandidateWindowPos(&pos, work, line, 200, 80);
  check(pos.x == 500 && pos.y == 500, "clamp: valid anchor untouched");

  // 左缘
  pos = {-50, 500};
  Moqi::clampCandidateWindowPos(&pos, work, line, 200, 80);
  check(pos.x == 8, "clamp: left edge -> work.left + 8");

  // 上缘
  pos = {500, -20};
  Moqi::clampCandidateWindowPos(&pos, work, line, 200, 80);
  check(pos.y == 8, "clamp: top edge -> work.top + 8");

  // 右缘：整窗左移
  pos = {1900, 500};
  Moqi::clampCandidateWindowPos(&pos, work, line, 200, 80);
  check(pos.x == 1920 - 8 - 200, "clamp: right edge slides left");

  // 右缘 + 窗比工作区宽：钉左缘
  pos = {1900, 500};
  const RECT narrowWork = makeRect(0, 0, 100, 1040);
  Moqi::clampCandidateWindowPos(&pos, narrowWork, line, 200, 80);
  check(pos.x == 8, "clamp: window wider than work pinned to left");

  // 底部放不下 + 输入行上方有空间 → 翻上方
  pos = {500, 1030};
  const RECT highLine = makeRect(500, 900, 560, 920);
  Moqi::clampCandidateWindowPos(&pos, work, highLine, 200, 80);
  check(pos.y == 900 - 8 - 80, "clamp: flips above input line");

  // 底部放不下 + 上方也没空间（输入行太靠上）→ 钉工作区底
  pos = {500, 1030};
  const RECT topLine = makeRect(500, 0, 560, 20);
  Moqi::clampCandidateWindowPos(&pos, work, topLine, 200, 80);
  check(pos.y == 1040 - 8 - 80, "clamp: cannot flip, pinned to bottom");

  // 窗比工作区还高：钉底得到负 y，必须被内层再夹回工作区上缘
  // （候选 40 行大字号时 height 可超工作区高度；内层 re-clamp 被删则
  // 本断言变红——上一格 height=80 钉底结果仍在区内，压不住这条分支）。
  pos = {500, 1030};
  Moqi::clampCandidateWindowPos(&pos, work, topLine, 200, 1600);
  check(pos.y == 8, "clamp: window taller than work pinned to top");

  // 尺寸未知（0）：左/上缘的点夹取仍生效；右/下缘不按整窗处理。
  // x=1915/y=1035 都越右/下缘线（>1912/>1032），任一守卫被删就会被夹走，
  // 一条断言锁死 width>0 与 height>0 两个守卫。
  pos = {-50, 500};
  Moqi::clampCandidateWindowPos(&pos, work, line, 0, 0);
  check(pos.x == 8, "clamp: zero size still point-clamps left edge");
  pos = {1915, 1035};
  Moqi::clampCandidateWindowPos(&pos, work, line, 0, 0);
  check(pos.x == 1915 && pos.y == 1035,
        "clamp: zero size skips window-width right/bottom clamp");

  // ---- decideCandidateMove / shouldDeferCandidateShow ----
  using Moqi::CandidateMoveAction;

  auto moveDecision = [](bool imeHostUsesImm, bool fromRealCaret,
                         bool captured, bool firstPlacement,
                         bool topChanged, bool windowVisible) {
    return Moqi::decideCandidateMove(
        {imeHostUsesImm, fromRealCaret, captured, firstPlacement,
         topChanged, windowVisible});
  };

  auto d0 = moveDecision(false, false, false, false, false, false);
  check(d0.action == CandidateMoveAction::Move &&
            std::wstring(d0.reason) == L"native-tsf",
        "move: native TSF (himc=0) old line still moves");

  auto d1 = moveDecision(true, false, false, false, false, false);
  check(d1.action == CandidateMoveAction::Skip &&
            std::wstring(d1.reason) == L"wait-trustworthy",
        "move: IMM host non-real-caret old line waits for trustworthy position");

  auto d2 = moveDecision(true, false, false, false, true, false);
  check(d2.action == CandidateMoveAction::Move &&
            std::wstring(d2.reason) == L"line-changed",
        "move: IMM host top changed -> move");

  auto d3 = moveDecision(true, false, true, false, false, false);
  check(d3.action == CandidateMoveAction::Move &&
            std::wstring(d3.reason) == L"anchor-final",
        "move: IMM host captured anchor -> move");

  auto d4 = moveDecision(true, false, false, true, false, false);
  check(d4.action == CandidateMoveAction::Move &&
            std::wstring(d4.reason) == L"first-placement",
        "move: IMM host first placement -> move");

  auto d5 = moveDecision(true, true, false, false, false, false);
  check(d5.action == CandidateMoveAction::Move &&
            std::wstring(d5.reason) == L"real-caret",
        "move: real-caret rect moves immediately, no defer gate");

  auto d6 = moveDecision(true, true, false, false, true, false);
  check(d6.action == CandidateMoveAction::Move &&
            std::wstring(d6.reason) == L"real-caret",
        "move: real-caret takes priority over line-changed");

  auto d7 = moveDecision(true, false, false, false, false, true);
  check(d7.action == CandidateMoveAction::Skip &&
            std::wstring(d7.reason) == L"wait-trustworthy",
        "move: visible window on old line still waits");

  check(!Moqi::shouldDeferCandidateShow(false, false, true, false, false, false),
        "show: native TSF (himc=0) never defers");
  check(!Moqi::shouldDeferCandidateShow(true, true, true, false, false, false),
        "show: real-caret rect never defers (v4)");
  check(!Moqi::shouldDeferCandidateShow(true, true, true, false, true, false),
        "show: real-caret rect with top changed never defers");
  check(!Moqi::shouldDeferCandidateShow(true, false, true, true, false, false),
        "show: IMM host visible same-position window is not deferred");
  check(Moqi::shouldDeferCandidateShow(true, false, true, false, false, false),
        "show: IMM host non-real-caret hidden old-line window is deferred");
  check(!Moqi::shouldDeferCandidateShow(true, false, true, false, false, true),
        "show: IMM host hidden top-changed window shows");
  check(!Moqi::shouldDeferCandidateShow(true, false, false, false, false, false),
        "show: IMM host captured anchor (non-provisional) shows");
  check(!Moqi::shouldDeferCandidateShow(true, false, true, false, true, false),
        "show: IMM host first placement shows");

  // 兜底不 capture 由 MoqiTextService::onCandidateShowFallback 保证：
  // 它只调用 applyCandidateWindowPosition(updateAnchor=false)，不发 inputRect
  // 查询，因此不会触发 70ms/second-key capture。纯函数层无对应入口。

  std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
