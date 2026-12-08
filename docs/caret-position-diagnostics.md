# TSF 候选窗定位问题诊断脚手架（Playbook）

> 来源：2026-12 网易邮箱大师 / Notepad4 候选窗跟随问题（v2 → v4）。
> 探针代码已于 v4 复测通过后从工作区移除；本文记录“下次遇到类似定位问题时，
> 如何快速搭一套只读探针并读懂它”。

---

## 0. 适用症状

- 候选窗先出现在**上一轮光标位置**，再跳到当前光标（“旧位置一闪”）。
- 换行后候选窗停在上一行，或先显示旧行再跳。
- 候选窗跑到屏幕左上角 / 行中间 / 盖住预编辑。
- 首次显示明显延迟，或组字结束后候选窗还在乱动。
- 某个宿主正常、另一个宿主异常（Qt / Electron / 记事本 / Office）。

---

## 1. 心智模型（先确认，再埋点）

1. **TSF 只提供 range 矩形，没有“光标”API。** `ITfContext::GetTextExt` 返回的是
   range 的外接矩形，宿主可以在组字开始后几十毫秒才更新它。
2. **宿主首键返回的 rect 可能是上一轮的旧矩形，而且看起来完全合法**
   （有宽度、有高度、在窗口内）。只靠“矩形是否合法”无法识别。
3. 真正新鲜的信号只有三类：
   - **系统插入符**：`GetGUIThreadInfo(hwndCaret)` + `ClientToScreen`，
     并校验归属 / 高度 / 工作区。数据里记为 `source=real-caret`。
   - **换行**：当前 `rect.top` 相对本轮第一个 provisional rect 的 top 发生变化。
   - **第二键 / 70ms 之后的 out-of-key 查询**：宿主此时通常已推送新位置。
4. **Show 和 move 是两个动作。** 旧代码先 `Show` 再 `move`，隐藏窗口保留旧坐标，
   用户就会先看到旧位置。修复方向是“隐藏窗口拿到可信位置再 Show”。
5. 探针必须**只读**：任何 `RequestEditSession` / `inputRect` 调用都可能改变冻结时机，
   探针本身就会制造 bug（v3 的 80ms 兜底就是这样踩坑的）。

---

## 2. 脚手架设计原则（硬性）

- **只读**：不写 composition、不改选区、不额外调用会触发 capture 的路径。
- **默认关闭 + 运行时开关**：环境变量或标记文件；每进程只读一次并缓存。
  改开关后必须重启目标进程（TSF DLL 在宿主进程里）。
- **门控必须前置**：先判断开关，再做 `GetFocus` / `ImmGetContext` / 字符串拼接。
  反面教材：`immProbeTrace()` 先做完整 IMM 查询，最后才在 `logTextServiceDebug`
  里判断 trace 是否开启。
- **单写者**：一个进程只开一个日志流，append；不要多线程各开各的。
- **低频 flush**：每 16 行或组字结束 flush，避免同步磁盘 IO 污染 70ms 测量。
- **统一时间基准**：每个进程在 `startComposition` 记录 `compositionStartTick_`，
  事件写 `t=+Nms`；同时写 `abs=GetTickCount()` 与自增 `seq`。
- **身份字段**：`pid/tid/exe`，因为 mailmaster 是多进程，且同一台机器可能同时测多个宿主。
- **字段优先于结论**：多记离散状态（keys/inKey/outOfKey/himc/provisional/topChanged/
  firstPlacement/windowVisible），不要只写“跳了/没跳”。

---

## 3. 最小事件集

| 事件 | 关键字段 | 回答什么问题 |
|---|---|---|
| `composition.start` | `t=0` | 一轮组字的起点 |
| `composition.end` / `endWithText` / `terminated` | `t`, `textLen` | 轮次边界、兜底是否越界 |
| `inputRect.enter` | `keys`, `inKey`, `outOfKey`, `composing`, `hasAnchor`, `hasLastGood`, `layoutPending`, `sinceLayout` | 这次查询发生在第几键、键内还是键外、锚点是否已冻结 |
| `inputRect.gate` | `branch=capture/frozen/...`, `keys`, `himc`, `elapsed`, `within70`, `gate70Pass`, `gate2Pass`, `rect` | 70ms / 第二键冻结判定为什么成立/不成立 |
| `inputRect.branch` | `branch=frozen/real-caret/imm32/...` | 命中哪条取数路径 |
| `inputRectFresh` | `source=real-caret / imm32-* / caret-line-fallback / selection / composition-start / none`, `rect`, `suspicious` | 本帧位置到底从哪来、是否可信 |
| `candidate.move` | `decision`, `reason`, `himc`, `source`, `provisional`, `firstTop`, `topChanged`, `firstPlacement`, `windowVisible`, `rect`, `lastAnchor` | 为什么移动/不移动、位置是否本轮可信 |
| `candidate.show` | `decision=show/defer/fallback`, `reason`, `himc`, `source`, `pending`, `visible`, `placed` | 首次显示是立即、推迟还是兜底；当时窗口状态 |
| `layout.arrival` | `t`, `composing` | 宿主 layout 通知到达时间（通常不可靠） |

### 判读要点

- `source=real-caret` 是强信号；`composition-start` / `selection` / `none` 通常是 TSF 值。
- `provisional=1` 表示锚点还没 capture，本帧位置可能是上一轮。
- `firstTop` 是本轮第一个 provisional rect 的 top（实际是上一轮锚点所在行）；
  `topChanged=1` 才是换行信号。
- `firstPlacement` = 窗口新建/重建或无上一轮锚点，此时允许直接放。
- `candidate.show` 本身不带 rect；位置要取它之前最近的 `candidate.move` 的 `rect`。

---

## 4. 代码骨架（以 v3 探针为参考）

### 4.1 接口（`libIME2/src/CaretProbe.h`）

```cpp
namespace Ime {
bool caretProbeEnabled();
void caretProbeLogEvent(const wchar_t* event, DWORD startTick,
                        const std::wstring& fields);
}
```

### 4.2 开关与写出（`TextService.cpp`）

```cpp
bool caretProbeIsEnabled() {
    static const bool enabled = []() {
        wchar_t value[16] = {};
        const DWORD n = ::GetEnvironmentVariableW(L"MOQI_CARET_PROBE", value, _countof(value));
        if (n > 0) return !(value[0] == L'0' && value[1] == L'\0');
        // 标记文件：%LOCALAPPDATA%\MoqiIM\caret-probe.enabled
        ...
    }();
    return enabled;
}

template <typename F>
void caretProbeLog(const wchar_t* event, DWORD startTick, F&& buildFields) {
    if (!caretProbeIsEnabled()) return;       // 门控在最前
    ... // 组 t=+Nms / abs / seq / pid / tid / exe
    line << buildFields();                    // 只有开启时才构造字段
    appendCaretProbeLogLine(line.str());
}
```

### 4.3 关键埋点位置

- `startComposition()`：记录 `compositionStartTick_`、`keysSinceCompositionStart_=0`，
  写 `composition.start`。
- `inputRect()` 入口：`inputRect.enter`（keys/inKey/outOfKey/layoutPending/sinceLayout）。
- `inputRect()` 的 70ms/第二键 gate：`inputRect.gate`（一定写 `branch=capture` 或
  `branch=frozen`，以及 `gate70Pass` / `gate2Pass`）。
- `inputRectFresh()` 的每个 `return true` 分支：`inputRectFresh source=... rect=...`。
- 主仓 `moveCandidateWindowToInputRect()`：`candidate.move`，写决策原因和 rect。
- 主仓 `showCandidates()` / `maybeShowPendingCandidateWindow()`：`candidate.show`。
- `OnLayoutChange`：`layout.arrival`。
- 组字结束：`composition.end` / `endWithText` / `terminated` + flush。

### 4.4 禁止事项

- 不要在探针里调用 `inputRect()` / `RequestEditSession` / `SetSelection`。
- 不要在 `WM_TIMER` 或热路径里同步写盘/flush。
- 不要在探针里“顺手”修正位置；探针只记录。

---

## 5. 开关与日志

- 开关：
  - 环境变量 `MOQI_CARET_PROBE=1`，或
  - 标记文件 `%LOCALAPPDATA%\MoqiIM\caret-probe.enabled`。
- 日志：`%LOCALAPPDATA%\MoqiIM\Log\tsf-caret-probe-YYYY-MM-DD.log`。
- 每进程缓存：**改开关后必须重启宿主进程**；已运行进程的 DLL 不会重新读。
- 宽字符流写出，中文注释可能按系统代码页落盘；分析脚本用 `errors="replace"`，
  关键字段都是 ASCII，不受影响。
- 32 位宿主加载的是 SysWOW64 的 DLL；从 64 位 PowerShell 看模块路径可能显示为
  `C:\Windows\System32`（WOW64 重定向），这是正常的。

---

## 6. 分析脚本模板（Python）

```python
import re, statistics
from collections import Counter, defaultdict

def field(line, name):
    m = re.search(r"(?:^| )" + re.escape(name) + r"=(\S+)", line)
    return m.group(1) if m else ""

def num(line, name):
    m = re.search(r"(?:^| )" + re.escape(name) + r"=(-?\d+)", line)
    return int(m.group(1)) if m else None

def rect(line):
    m = re.search(r"(?:^| )rect=\(([^)]*)\)", line)
    return [int(x) for x in m.group(1).split(",")] if m else None

groups, cur = [], None
for no, line in enumerate(open(LOG, encoding="utf-8", errors="replace"), 1):
    ev = field(line, "ev")
    if ev == "composition.start":
        cur = {"start": no, "exe": field(line, "exe"), "events": []}
        groups.append(cur)
    if cur is None or not ev:
        continue
    cur["events"].append((no, ev, line))

for g in groups:
    evs = g["events"]
    shows = [(no, l) for no, ev, l in evs if ev == "candidate.show"]
    moves = [(no, l) for no, ev, l in evs if ev == "candidate.move"]
    cap = next(((no, l) for no, ev, l in evs
                if ev == "inputRect.gate" and "branch=capture" in l), None)
    cap_top = rect(cap[1])[1] if cap else None

    # 第一次真正显示（跳过 defer）；取它之前最近的 move 作为显示位置
    first_show = next(((no, l) for no, l in shows
                       if field(l, "decision") in ("show", "fallback")), None)
    before = [m for m in moves if first_show and m[0] < first_show[0]]
    shown_top = rect(before[-1][1])[1] if before and rect(before[-1][1]) else None

    old_line = shown_top is not None and cap_top is not None and shown_top != cap_top
    print(g["exe"], g["start"], "first_show", field(first_show[1], "decision"),
          field(first_show[1], "reason"), "cap_top", cap_top,
          "shown_top", shown_top, "OLD_LINE" if old_line else "")

    # 异常检查
    fallback = next(((no, l) for no, l in shows if field(l, "decision") == "fallback"), None)
    line_changed = next(((no, l) for no, l in moves if field(l, "reason") == "line-changed"), None)
    if fallback and line_changed and fallback[0] < line_changed[0]:
        print("  FALLBACK_BEFORE_LINE_CHANGED", fallback[0], line_changed[0])
    if any(field(l, "reason") == "no-position" for no, l in shows):
        print("  NO_POSITION_FALLBACK")
```

建议每次先跑三类统计：

1. 按 `exe` 分组、按轮次列 `first show` 的 decision/reason/t/位置。
2. 首次显示 `top` 与本轮 capture `top` 是否相同（旧行显示率，期望 0）。
3. 异常：`fallback` 早于 `line-changed`、`no-position`、Show 后无 move、
   `pending=1` 延续到 `composition.end` 之后、兜底在 end 之后触发。

---

## 7. 判读手册（症状 → 看什么）

| 症状 | 先看 | 结论 |
|---|---|---|
| 旧位置一闪 | `candidate.show` 之前最近的 `candidate.move.rect` vs 本轮 `inputRect.gate branch=capture.rect` 的 top | top 不同 = 先显示了旧行 |
| 换行后停在上一行 | `candidate.move.reason` 是否出现 `line-changed`；`firstTop` / `topChanged` | 没有 line-changed 或 topChanged 没被识别 |
| 首次显示很慢 | 第一条非 `defer` 的 `candidate.show.t` | > 80ms 说明在等兜底 |
| 一直不显示 | `candidate.show pending=1`、`visible=0`、`placed=0` | 兜底没触发 / timer 没建 |
| 到左上角 | `inputRectFresh source=none` / rect=(0,0,...) / `suspicious=1` | 取到了废矩形，应拒绝而不是采用 |
| 冻结过早/过晚 | `inputRect.gate keys/inKey/outOfKey/within70/gate70Pass/gate2Pass` | 哪个条件先满足 |
| 原生 TSF 被误判 | `candidate.* himc=0/1` + `source=real-caret` 分布 | himc 检测或 real-caret 判据问题 |
| 兜底反而触发冻结 | 兜底前后是否出现 `inputRect.gate branch=capture` | 兜底路径不应调用 inputRect |

**经验值（本次数据）**

- 70ms gate + 第二键：28 轮里 capture 全部由第二键触发，70ms 从未先触发。
- 换行轮最晚 top 变化 +47ms；第一版 50ms 兜底只有 3ms 余量，最终取 80ms。
- MailMaster：`source` 全为 `composition-start/selection/none`，`real-caret=0`。
- Notepad4：`source` 52/52 为 `real-caret`。
- real-caret 宿主若仍走 defer，首次显示会多等 ~94–109ms。

---

## 8. 本次案例（v2 → v4）

1. **v2 现象**：`showCandidates` 先 Show、后 move，隐藏窗口保留旧坐标。
   探针显示 28 轮里首次 move 经常是旧行。
2. **v3**：引入 `InputRectState(Usable/Provisional)`、换行判断、隐藏时 defer Show、
   80ms 兜底、按 HIMC 启用。结果：MailMaster 旧行首次显示 0/6。
   但探针发现兜底的异步 `inputRect` 以 `keys=1/outOfKey=1/gate70Pass=1`
   触发了 capture（Notepad4 第 740/819/898/977/1056 行）——**兜底参与了冻结**。
3. **v4**：
   - 兜底改为只用缓存的 provisional rect + `applyCandidateWindowPosition(updateAnchor=false)`，
     不查询 inputRect，因此不 capture。
   - 推迟显示条件从“HIMC=1”改为“HIMC=1 且本次 rect 非 real-caret”；
     `inputRect` 输出 `InputRectInfo{state, fromRealCaret}`。
4. 结论：`real-caret` 是比 HIMC 更精确的“位置是否新鲜”判据；但保留 HIMC 作为
   附加条件，避免把无 real-caret 的原生 TSF 宿主也纳入 defer（本机无样本）。

---

## 9. 踩坑清单

1. **探针触发 capture**：在兜底/日志里调用 `inputRect` 或 `RequestEditSession`，
   会顺带满足 70ms 条件，改变冻结。探针必须完全只读。
2. **门控太晚**：先做 `GetFocus` / `ImmGetContext` / 字符串构造，最后才判断开关。
   开关判断必须是函数第一行。
3. **每进程缓存**：改环境变量/标记文件后不重启宿主，探针不会生效/失效。
4. **多进程宿主**：mailmaster 有 6+ 个进程；日志按 pid/tid/exe 分组，别假设单进程。
5. **WOW64 路径重定向**：32 位进程加载 SysWOW64 DLL，但 64 位 PowerShell 里
   `Module.FileName` 可能显示 System32；用 `ModuleMemorySize` 和文件哈希交叉确认。
6. **DLL 哈希非确定**：MSVC 每次链接会写时间戳/PDB GUID，同源码重编哈希会变；
   用源码状态 + 测试结果确认，别只比哈希。
7. **日志编码**：宽字符流按系统代码页落盘；分析脚本对中文用 `errors="replace"`，
   只用 ASCII 字段做判断。
8. **flush 污染时序**：逐行 flush 会拖慢热路径；用 16 行/组字结束批量 flush。
9. **采样偏差**：只测“正常同行打字”不够，必须覆盖换行、点别处、候选窗隐藏后
   再打字、不同宿主（IMM/TSF/real-caret）。
10. **先 Show 后 move**：任何“先显示再定位”的路径都会闪旧位置；隐藏窗口必须
    等到可信位置或兜底再 Show。

---

## 10. 拆除探针清单

复测通过后，按下面顺序拆（本次已执行）：

1. `rg -n "caretProbe|CaretProbe|immProbeTrace|compositionStartTickForProbe"`。
2. 删除 `libIME2/src/CaretProbe.h` 与主仓 `#include`。
3. 删除 `caretProbeLog/LogEvent/Enabled/IsEnabled/flush` 及所有调用点。
4. 删除只服务于探针的成员：`compositionStartTick_`（若仅探针使用）、
   `keysSinceCompositionStart_`、`caretProbeLayoutTick_`、`caretProbeLayoutPending_`。
5. 删除 `immProbeTrace()` 及其调用（注意它是无条件执行的，即使日志关闭也有成本）。
6. 删除主仓 `logCandidateShow` 与 `lastRectFromRealCaret_`（若只用于日志）。
7. 32/64 位重新编译，跑 `candidate_geometry_test`。
8. 尺寸 sanity：去掉探针后 32 位 DLL 应回到 ~695 KB 量级。
9. 部署需单独授权；替换前保留 `SysWOW64` 原版备份，只换 32 位，不动 System32。
10. 复测确认行为不变后，再提交/清理 patch。

---

## 11. 快速复用 Checklist

- [ ] 先用一句话写清“假设 → 需要哪些字段验证”。
- [ ] 探针只读，默认关闭，门控前置。
- [ ] 统一 `t=+ms`、`abs`、`seq`、`pid/tid/exe`。
- [ ] 覆盖 `composition.start/end`、`inputRect.enter/gate/branch/fresh`、
      `candidate.move/show`、`layout.arrival`。
- [ ] 先跑三类场景：同行、换行、候选窗隐藏后同行。
- [ ] 分析脚本先跑异常检查（旧行、fallback 早于 line-changed、no-position、
      end 后事件）。
- [ ] 结论必须能落到“哪个事件 + 哪个字段 + 哪一行日志”。
- [ ] 拆探针后重编两种位数并跑测试，再谈部署。

---

## 12. 相关文件（历史参考）

- `libIME2/src/TextService.cpp`：`inputRect` / `inputRectFresh` / 70ms gate。
- `MoqiTextService/MoqiTextService.cpp`：`showCandidates` / `moveCandidateWindowToInputRect`
  / `onCandidateShowFallback`。
- `MoqiTextService/CandidateClamp.h`：`decideCandidateMove` / `shouldDeferCandidateShow` 纯函数。
- `HANDOVER-caret-follow.md`：v3/v4 的实测数据与部署记录。
