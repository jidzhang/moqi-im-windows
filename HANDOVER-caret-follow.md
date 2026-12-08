# HANDOVER：候选窗光标跟随（网易邮箱）— 2026-12-08

## 1. 背景与根因
- TSF 只提供 range 矩形，没有“光标”API；网页/Qt 宿主（网易邮箱大师，32 位，HIMC=1）首键时返回上一轮的旧矩形，且看起来完全合法。
- 历史 4~5 轮修改（eee608a / 9d2f6fd / 34569a6 / ae975a7 + 网易邮箱 WIP）是事故驱动叠加：第 3 轮“组字锚点冻结”修 Sublime，引出网易邮箱回归；WIP 用 70ms/第二键推迟冻结绕过。
- 探针数据（28 轮）证明：锚点 capture 本身是新鲜的（28/28 由第二键触发，70ms 从未触发）。用户看到的“旧位置一闪再跳回”来自 **showCandidates 先 Show、后 move**，且隐藏窗口保留旧坐标。
- 首次 layout 通知不可靠（15/18 跳变轮 layout 后仍是旧行）；可靠信号是“top 相对本轮首个临时 rect 发生变化（换行）”。

## 2. 已提交（未 push）
- libIME2：3a63b86 selection 分数下限；34d8c34 只读会话不写 dummy anchor（EditSession::allowWrite）；f8774c0 adjusted 后重新打分；aec4297 收紧 caret 归属；e14bf7b 拒绝 clipped 矩形。
- 主仓：452dc20 onLayoutChange 传 allowWrite=false + 子模块指针。

## 3. 工作区未提交
- libIME2：网易邮箱 WIP（退化 caret <8px 拒收、70ms/第二键推迟冻结，117 行）。
- caret 探针（默认关闭，开关 %LOCALAPPDATA%\MoqiIM\caret-probe.enabled 或 MOQI_CARET_PROBE=1；日志 %LOCALAPPDATA%\MoqiIM\Log\tsf-caret-probe-*.log）。
- v3 修复：InputRectState(Usable/Provisional)、decideCandidateMove/shouldDeferCandidateShow 纯函数、推迟首次 Show、80ms 兜底定时器、按 HIMC 启用。38 单测通过。
- patch：C:\Users\TEST\AppData\Local\Temp\opencode\fix-v3*.patch / probe-v3*.patch（v1、v2 作废）。

## 4. v3 实测
- 网易邮箱：旧行首次显示 0/6，用户确认跳变消失。
- 已知问题：(a) 兜底定时器的异步查询触发了 70ms 冻结（Notepad4 日志行 740/819/898/977/1056），违背“兜底不影响冻结”；(b) HIMC 判据过宽，Notepad4（real-caret）也被推迟 94~109ms。

## 5. v4 状态（2026-12-08 已部署，待复测）

### 5.1 改动（两处，其余不动）
1. **兜底不参与冻结**：`onCandidateShowFallback` 不再 `RequestEditSession` + `inputRect`，只用 move 阶段缓存的 `lastProvisionalRect_` 调 `applyCandidateWindowPosition(..., updateAnchor=false)`，然后 Show。兜底路径没有任何 `inputRect` 调用，因此不会触发 70ms/second-key capture，也不会写 `lastCommittedAnchor_`。删除 `candidateShowFallbackDue_` 与 `decideCandidateMove` 的 `fallback-due` 分支。
   - 与 v3 之前冻结行为的等价性：capture 只可能来自原有的第二键键内查询或正常 out-of-key 查询；v4 兜底不新增、不减少任何查询，不写锚点。showCandidates 在 defer 分支仍只做一次与 v3 前相同的 move 尝试。因此同一输入序列下，冻结时机与冻结矩形逐条等价。
2. **推迟显示判据改为 “HIMC=1 且本次 rect 非 real-caret”**：`libIME2` 的 `inputRect` 输出 `InputRectInfo{state, fromRealCaret}`，`inputRectFresh` 在真系统插入符快路（已过归属/高度/工作区校验）置 `fromRealCaret=true`；主仓不重复判定。`decideCandidateMove` 对 `fromRealCaret` 直接返回 `move/real-caret`；real-caret 时立即 move/Show，不 defer、不启动兜底。
   - 保留 HIMC 作为附加条件的理由：`himc=0` 的原生 TSF 宿主原本就是立即 Show（v3 未改），去掉 HIMC 会把“没有 real-caret 的 TSF 宿主”也纳入 defer，但本机没有这类样本验证其 rect 是否新鲜；保留 `HIMC && !real-caret` 范围最小、最保守。数据侧：MailMaster real-caret=0（composition-start/selection/none），Notepad4 real-caret=52/52。

### 5.2 构建与测试
- **已部署版（去探针）**：32 位 `build-vs32\...\MoqiTextService.dll`，695,296 bytes，SHA256 `B419B3F918E300033F0F78D0615CB27452F385461575C09AB68950E97DCEF4AE`。
- **64 位（已编译，未部署）**：852,480 bytes，SHA256 `688F4E218A8F2DF574F97EE825ABF93E063F87874CBD71C2D20951B191F97C5A`；System32 未替换。
- `candidate_geometry_test`：x86 与 x64 均 **40 passed, 0 failed**（real-caret 立即 move/不 defer、real-caret 优先于 line-changed、非 real-caret 保持 v3 等待）。
- 探针已于复测通过后从源码移除；`CaretProbe.h`、`caretProbe*`、`immProbeTrace`、`logCandidateShow`、`lastRectFromRealCaret_` 均已删除。

### 5.3 部署结果
- 已退出 mailmaster（含多进程），UAC 仅复制 32 位去探针 v4 到 `C:\Windows\SysWOW64\MoqiTextService.dll`；SHA256 `B419B3F9…F4AE`，695,296 bytes。
- 原版备份 `.bak-before-caretprobe-20261208-082551` 未动，SHA256 `8D49CD7215764A8E99020EBADEB7611EE3D7098BB9AF815F1BBA3AFED46B7940`（695,296 bytes）。
- System32 的 64 位 DLL 未替换，SHA256 `15AC19F5D478421D65758DC1588DECF56F9D5407D2900AD05A645C139EDF08D9`。
- mailmaster 已重启；进程加载 `MoqiTextService.dll`，`ModuleMemorySize=712,704 (0xAE000)`，与去探针 32 位映像一致。
- 旧日志已改名 `tsf-caret-probe-2026-12-08.before-v4.log`；探针关闭，不再生成新日志。

### 5.4 patch / 提交脚本（已归档，不提交）
- `fix-v4.patch`、`fix-v4-libIME2.patch`、`fix-v4-main.patch`（v3 干净版 → 去探针 v4 的增量）与拆分提交补丁 `c4-*.patch`、`commit-v4.ps1` 均已归档到 `\\vmware-host\Shared Folders\dev\IME\MoqiIME\caret-v4-archive\`，不在仓库内。
- 本次实际提交为 3 个代码提交 + 1 个文档提交，均未 push。

### 5.5 复测清单与日志判据
a) 网易邮箱：一个字上屏、等候选窗消失，**同一行**接着打（覆盖 v3 未测的“隐藏+同行+兜底”）。
   - 期望首次显示位置正确；`candidate.show decision=fallback reason=timeout` 所在轮次，fallback 前后**没有**新的 `inputRect.gate branch=capture`（只有正常键外查询的 capture）。
   - 换行/点别处再打：仍无旧行闪现；`candidate.move reason=line-changed` 后直接显示。
b) Notepad4：同一行打字，候选窗应立即出现（无 ~94ms 延迟）。
   - 期望日志：`source=real-caret`、`reason=real-caret`，该轮**没有** `decision=defer`、没有 `fallback`。

### 5.6 恢复
- 退出 mailmaster 后管理员 PowerShell：
  `Copy-Item 'C:\Windows\SysWOW64\MoqiTextService.dll.bak-before-caretprobe-20261208-082551' 'C:\Windows\SysWOW64\MoqiTextService.dll' -Force`
- 备份 SHA256 必须仍为 `8D49CD72…B7940`；恢复后重启 mailmaster。

### 5.7 剩余风险
- 兜底改为“用最后一次 provisional rect 显示”：若 80ms 内既没换行也没 capture，而宿主实际已换行但没任何查询，候选窗会短暂停在旧行直到下一次 move；这是“绝不提前闪旧行”的取舍。
- 兜底不再查询后，`real-caret` 为主的宿主（Notepad4）不会再出现兜底延迟；但若某个 himc=1 且无 real-caret 的宿主 80ms 内完全不发 out-of-key 查询，仍会等兜底。

### 5.8 探针移除与诊断文档（2026-12-08）
- 复测通过后按“只读、默认关闭”原则把探针整体移除：`CaretProbe.h`、`caretProbe*` 埋点、`immProbeTrace()`、`logCandidateShow`、`lastRectFromRealCaret_` 均删除。
- 顺带移除 `immProbeTrace()` 的无条件热路径调用（原实现先做 IMM 查询/字符串构造，最后才判断 trace 开关）。
- 诊断经验已整理到 `docs/caret-position-diagnostics.md`：事件模型、字段判读、Python 分析模板、v2→v4 案例、踩坑清单、拆除清单和复用 checklist。
- 去探针构建已通过 32/64 位单测并**已部署**到 SysWOW64（SHA256 `B419B3F9…F4AE`）。

### 5.9 提交记录（未 push）
- libIME2：`297c3d1` wip(caret): 网易邮箱 caret 取数与来源判定基线；`adbab7e` feat(caret): InputRectState 输出来源，real-caret 走可信快路。
- 主仓：`c48bc97` fix(tsf): real-caret 立即显示；兜底不再触发 70ms capture；子模块指针已同步。
- 文档：本文件与 `docs/caret-position-diagnostics.md` 所在提交（docs）。
- `scripts/caret-v4/` 与 `commit-v4.ps1` 不提交，已归档到 `\\vmware-host\Shared Folders\dev\IME\MoqiIME\caret-v4-archive\`。

## 6. 部署 / 恢复
- 32 位 DLL：C:\Windows\SysWOW64\MoqiTextService.dll（当前为去探针 v4，SHA256 B419B3F9…F4AE）。
- 原版备份：C:\Windows\SysWOW64\MoqiTextService.dll.bak-before-caretprobe-20261208-082551（SHA256 8D49CD72…B7940）。
- 恢复：退出 mailmaster 后管理员 PowerShell `Copy-Item <备份> C:\Windows\SysWOW64\MoqiTextService.dll -Force`。

## 7. 长期待办
- 报告 E1/E2：AnchorProvider / AnchorResolver / AnchorState 抽象；去掉双重夹取；systemUiLineHeight 按 DPI 缓存；探针热路径门控。
