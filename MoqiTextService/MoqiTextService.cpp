//
//	Copyright (C) 2013 Hong Jen Yee (PCMan) <pcman.tw@gmail.com>
//
//	This library is free software; you can redistribute it and/or
//	modify it under the terms of the GNU Library General Public
//	License as published by the Free Software Foundation; either
//	version 2 of the License, or (at your option) any later version.
//
//	This library is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
//	Library General Public License for more details.
//
//	You should have received a copy of the GNU Library General Public
//	License along with this library; if not, write to the
//	Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
//	Boston, MA  02110-1301, USA.
//

#include "MoqiTextService.h"
#include "CandidateClamp.h"
#include "KeyGuardLog.h"
#include <assert.h>
#include <string>
#include <algorithm>
#include <libIME2/src/DebugLogConfig.h>
#include <libIME2/src/DebugLogFile.h>
#include <libIME2/src/ComPtr.h>
#include <libIME2/src/Utils.h>
#include <libIME2/src/LangBarButton.h>
#include "MoqiImeModule.h"
#include "resource.h"
#include <Shellapi.h>
#include <sys/stat.h>
#include <cwctype>
#include <fstream>
#include <sstream>

using namespace std;

namespace Moqi {

namespace {

std::wstring currentProcessPath();
std::wstring processBaseName(const std::wstring& imagePath);
std::wstring timestampNow();
std::wstring formatDebugLogLine(const std::wstring& message);
constexpr wchar_t kDefaultCommentFontFace[] = L"Consolas";
// 候选默认字体：必须是中文字形齐全的字体。Segoe UI 无 CJK 字形，GDI 回退
// 会落到宋体（2026-11-03 用户重启后实报"候选字都是宋体"）。
constexpr wchar_t kDefaultCandFontFace[] = L"Microsoft YaHei UI";
constexpr ULONGLONG kCandidateWindowMoveThrottleMs = 50;

bool callClientFilterKeyDown(Client* client, Ime::KeyEvent& keyEvent, bool& sehCaught) {
	sehCaught = false;
	__try {
		return client->filterKeyDown(keyEvent);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		sehCaught = true;
		return false;
	}
}

bool callClientOnKeyDown(Client* client, Ime::KeyEvent& keyEvent, Ime::EditSession* session, bool& sehCaught) {
	sehCaught = false;
	__try {
		return client->onKeyDown(keyEvent, session);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		sehCaught = true;
		return false;
	}
}

bool callClientFilterKeyUp(Client* client, Ime::KeyEvent& keyEvent, bool& sehCaught) {
	sehCaught = false;
	__try {
		return client->filterKeyUp(keyEvent);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		sehCaught = true;
		return false;
	}
}

bool callClientOnKeyUp(Client* client, Ime::KeyEvent& keyEvent, Ime::EditSession* session, bool& sehCaught) {
	sehCaught = false;
	__try {
		return client->onKeyUp(keyEvent, session);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		sehCaught = true;
		return false;
	}
}

bool callClientOnPreservedKey(Client* client, const GUID& guid, Ime::EditSession* session, bool& sehCaught) {
	sehCaught = false;
	__try {
		return client->onPreservedKey(guid, session);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		sehCaught = true;
		return false;
	}
}

void appendCandidateWindowLog(const std::wstring& message) {
	if (!Ime::isTraceLoggingEnabled()) {
		return;
	}

	const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA");
	if (!localAppData || !*localAppData) {
		return;
	}

	std::wstring logDir = std::wstring(localAppData) + L"\\MoqiIM\\Log";
	std::wstring logPath = Ime::DebugLogFile::prepareDailyLogFilePath(
		logDir, L"candidate-window.log");
	if (logPath.empty()) {
		return;
	}

	std::wofstream stream(logPath, std::ios::app);
	if (!stream.is_open()) {
		return;
	}
	stream << formatDebugLogLine(message) << L"\n";
}

// 把候选窗锚点（输入行左下角）夹取到工作区内。锚点不被任何显示器包含时
// （应用上报空矩形或离屏坐标，多显示器上会把候选窗送到隔壁屏或钉死在
// 虚拟屏角落），以焦点窗口所在显示器的工作区为基准重排；底部放不下时
// 优先翻到输入行上方，竖排/多行候选窗按整窗尺寸处理。
void clampCandidateWindowAnchor(HWND candidateHwnd, const RECT& textRect, POINT* pos) {
	// 微软拼音行为：候选框与输入行始终同屏。以输入行（textRect）所在
	// 显示器为基准夹取整窗；不再按锚点选屏——打字到屏 1 右缘时锚点会
	// 漂过屏缘，MonitorFromPoint 会选中隔壁屏 2，整窗被钉在屏 2 左缘。
	HMONITOR monitor = ::MonitorFromRect(&textRect, MONITOR_DEFAULTTONEAREST);
	if (monitor == nullptr ||
	    ::MonitorFromWindow(::GetFocus(), MONITOR_DEFAULTTONEAREST) == nullptr) {
		// 输入行选不出可用显示器时的兜底：焦点窗口所在屏
		HWND focus = ::GetFocus();
		HWND anchor = focus ? focus : ::GetForegroundWindow();
		monitor = anchor
			? ::MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST)
			: ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTONEAREST);
	}
	MONITORINFO info{};
	info.cbSize = sizeof(info);
	if (!::GetMonitorInfo(monitor, &info)) {
		return;
	}
	const RECT work = info.rcWork;

	int width = 0;
	int height = 0;
	RECT windowRect{};
	if (candidateHwnd && ::GetWindowRect(candidateHwnd, &windowRect)) {
		width = windowRect.right - windowRect.left;
		height = windowRect.bottom - windowRect.top;
	}

	// 纯几何夹取在 CandidateClamp.h（供单测）；此处只负责 Win32 取数。
	clampCandidateWindowPos(pos, work, textRect, width, height);

	if (Ime::isTraceLoggingEnabled()) {
		std::wostringstream log;
		log << L"[clampCandidateWindowAnchor] clamped pos=(" << pos->x << L"," << pos->y << L")"
			<< L" text_rect=(" << textRect.left << L"," << textRect.top << L"," << textRect.right << L"," << textRect.bottom << L")"
			<< L" size=" << width << L"x" << height;
		appendCandidateWindowLog(log.str());
	}
}

void appendTsfDebugLog(const std::wstring& message) {
	if (!Ime::isTraceLoggingEnabled()) {
		return;
	}

	const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA");
	if (!localAppData || !*localAppData) {
		return;
	}

	std::wstring logDir = std::wstring(localAppData) + L"\\MoqiIM\\Log";
	std::wstring logPath = Ime::DebugLogFile::prepareDailyLogFilePath(
		logDir, L"tsf-debug.log");
	if (logPath.empty()) {
		return;
	}

	std::wofstream stream(logPath, std::ios::app);
	if (!stream.is_open()) {
		return;
	}
	stream << message << L"\n";
}

std::wstring toLowerCopy(std::wstring value) {
	std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
		return static_cast<wchar_t>(std::towlower(ch));
	});
	return value;
}

std::wstring currentProcessPath() {
	std::wstring buffer(MAX_PATH, L'\0');
	DWORD len = ::GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
	if (len == 0) {
		return L"";
	}
	while (len >= buffer.size() - 1) {
		buffer.resize(buffer.size() * 2);
		len = ::GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
		if (len == 0) {
			return L"";
		}
	}
	buffer.resize(len);
	return buffer;
}

std::wstring processBaseName(const std::wstring& imagePath) {
	const size_t pos = imagePath.find_last_of(L"\\/");
	return pos == std::wstring::npos ? imagePath : imagePath.substr(pos + 1);
}

std::wstring currentProcessName() {
	const std::wstring exeName = processBaseName(currentProcessPath());
	return exeName.empty() ? L"<unknown>" : exeName;
}

std::wstring processPathForPid(DWORD pid) {
	if (pid == 0) {
		return L"";
	}

	HANDLE processHandle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!processHandle) {
		return L"";
	}

	std::wstring buffer(MAX_PATH, L'\0');
	DWORD len = static_cast<DWORD>(buffer.size());
	while (!::QueryFullProcessImageNameW(processHandle, 0, &buffer[0], &len)) {
		const DWORD error = ::GetLastError();
		if (error != ERROR_INSUFFICIENT_BUFFER) {
			::CloseHandle(processHandle);
			return L"";
		}
		buffer.resize(buffer.size() * 2);
		len = static_cast<DWORD>(buffer.size());
	}

	::CloseHandle(processHandle);
	buffer.resize(len);
	return buffer;
}

std::wstring boolText(bool value) {
	return value ? L"true" : L"false";
}

std::wstring timestampNow() {
	SYSTEMTIME st{};
	::GetLocalTime(&st);
	wchar_t buffer[64] = {0};
	_snwprintf_s(buffer, _countof(buffer), _TRUNCATE,
		L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
		st.wYear, st.wMonth, st.wDay,
		st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
	return buffer;
}

std::wstring formatDebugLogLine(const std::wstring& message) {
	std::wostringstream line;
	line << L"[" << timestampNow() << L"]"
	     << L"[pid=" << ::GetCurrentProcessId() << L"]"
	     << L"[tid=" << ::GetCurrentThreadId() << L"]"
	     << L"[exe=" << currentProcessName() << L"] "
	     << message;
	return line.str();
}

void logDebug(const std::wstring& message) {
	if (!Ime::isTraceLoggingEnabled()) {
		return;
	}
	const std::wstring formatted = formatDebugLogLine(message);
	::OutputDebugStringW((formatted + L"\n").c_str());
	appendTsfDebugLog(formatted);
}

std::wstring guidToString(REFGUID guid) {
	LPOLESTR buffer = nullptr;
	if (FAILED(::StringFromCLSID(guid, &buffer))) {
		return L"<guid-convert-failed>";
	}
	std::wstring result{buffer};
	::CoTaskMemFree(buffer);
	return result;
}

std::wstring foregroundWindowSummary() {
	HWND hwnd = ::GetForegroundWindow();
	DWORD pid = 0;
	const DWORD tid = hwnd ? ::GetWindowThreadProcessId(hwnd, &pid) : 0;
	const std::wstring fgExe = processBaseName(processPathForPid(pid));
	std::wostringstream stream;
	stream << L"fg_hwnd=0x" << std::hex << reinterpret_cast<UINT_PTR>(hwnd) << std::dec
	       << L" fg_pid=" << pid
	       << L" fg_exe=" << (fgExe.empty() ? L"<unknown>" : fgExe)
	       << L" fg_tid=" << tid;
	return stream.str();
}

std::wstring keyEventSummary(const Ime::KeyEvent& keyEvent) {
	std::wostringstream stream;
	stream << L"vk=" << keyEvent.keyCode()
	       << L" char=" << keyEvent.charCode()
	       << L" scan=" << static_cast<unsigned int>(keyEvent.scanCode())
	       << L" ext=" << boolText(keyEvent.isExtended())
	       << L" repeat=" << keyEvent.repeatCount();
	return stream.str();
}

bool isOrdinaryPrintableKey(const Ime::KeyEvent& keyEvent) {
	return keyEvent.charCode() >= 0x20 &&
	       keyEvent.charCode() != 0x7f &&
	       !keyEvent.isKeyDown(VK_CONTROL) &&
	       !keyEvent.isKeyDown(VK_MENU);
}

bool shouldForceUiLessForProcess(const std::wstring& imagePath) {
	const std::wstring lowerPath = toLowerCopy(imagePath);
	const std::wstring lowerBaseName = processBaseName(lowerPath);
	if (lowerBaseName == L"war3.exe" || lowerBaseName == L"minecraft.windows.exe") {
		return true;
	}
	if ((lowerBaseName == L"javaw.exe" || lowerBaseName == L"java.exe") &&
		(lowerPath.find(L"minecraft") != std::wstring::npos ||
		 lowerPath.find(L".minecraft") != std::wstring::npos ||
		 lowerPath.find(L"mojang") != std::wstring::npos)) {
		return true;
	}
	return false;
}

bool shouldEnableDummyAnchorCompatForProcess(const std::wstring& imagePath) {
	const std::wstring lowerBaseName = processBaseName(toLowerCopy(imagePath));
	return lowerBaseName == L"steamwebhelper.exe" ||
	       lowerBaseName == L"steam.exe" ||
	       lowerBaseName == L"gameoverlayui.exe" ||
	       lowerBaseName == L"cs2.exe" ||
	       lowerBaseName == L"csgo.exe";
}

bool shouldDisableInlinePreeditForProcess(const std::wstring& imagePath) {
	const std::wstring lowerBaseName = processBaseName(toLowerCopy(imagePath));
	return lowerBaseName == L"cs2.exe" || lowerBaseName == L"csgo.exe";
}

bool shouldDisableTsfCandidateUiForProcess(const std::wstring& imagePath) {
	const std::wstring lowerBaseName = processBaseName(toLowerCopy(imagePath));
	return lowerBaseName == L"cs2.exe" || lowerBaseName == L"csgo.exe";
}

}

TextService::TextService(ImeModule* module):
	Ime::TextService(module),
	client_(nullptr),
	messageWindow_(nullptr),
	messageTimerId_(0),
	candidateFocusWatchdogTimerId_(0),
	validCandidateListElementId_(false),
	candidateListElementId_(0),
	shouldShowCandidateWindowUI_(true),
	manualUiLessOverride_(false),
	autoUiLessOverride_(shouldForceUiLessForProcess(currentProcessPath())),
	autoDummyAnchorCompat_(shouldEnableDummyAnchorCompatForProcess(currentProcessPath())),
	autoInlinePreeditDisabled_(shouldDisableInlinePreeditForProcess(currentProcessPath())),
	autoDisableTsfCandidateUi_(shouldDisableTsfCandidateUiForProcess(currentProcessPath())),
	candidateWindow_(nullptr),
	showingCandidates_(false),
	pendingCandidateRecovery_(false),
	hasAppliedCandidateContent_(false),
	hasAppliedCandidateCursor_(false),
	appliedCandidateCursor_(0),
	hasLastCandidateWindowPos_(false),
	lastCandidateWindowPos_{0, 0},
	lastCandidateWindowMoveTick_(0),
	hasLastCommittedAnchor_(false),
	candidateWindowPlaced_(false),
	hasFirstProvisionalTop_(false),
	firstProvisionalTop_(0),
	pendingCandidateShow_(false),
	hasLastProvisionalRect_(false),
	lastProvisionalRect_{},
	candidateShowFallbackTimerId_(0),
	imeHostUsesImm_(false),
	updateFont_(false),
	appliedCandidateDpi_(0),
	candPerRow_(9),
	candSpacing_(20),
	selKeys_(L"1234567890"),
	candUseCursor_(true),
	candCommentFontName_(kDefaultCommentFontFace),
	candFontSize_(14),
	candCommentFontSize_(12),
	candBackgroundColor_(RGB(255, 255, 255)),
	candHighlightColor_(RGB(198, 221, 249)),
	candTextColor_(RGB(0, 0, 0)),
	candHighlightTextColor_(RGB(0, 0, 0)),
	candCommentColor_(RGB(0, 0, 0)),
	candCommentHighlightColor_(RGB(0, 0, 0)),
	inlinePreedit_(true),
	autoPairQuotes_(false),
	suppressNextCompositionTerminatedNotification_(false),
	candidatePreeditCursor_(0),
	currentLangProfile_(GUID_NULL) {
	shouldShowCandidateWindowUI_ = !effectiveUiLess();

	// font for candidate and mesasge windows
	font_ = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
	LOGFONT lf;
	GetObject(font_, sizeof(lf), &lf);
	lf.lfHeight = candFontHeight(); // FIXME: make this configurable
	lf.lfWeight = FW_NORMAL;
	font_ = CreateFontIndirect(&lf);
	lf.lfHeight = candCommentFontHeight();
	const std::wstring& commentFontName =
		candCommentFontName_.empty() ? std::wstring(kDefaultCommentFontFace) : candCommentFontName_;
	wcsncpy_s(lf.lfFaceName, _countof(lf.lfFaceName), commentFontName.c_str(), _TRUNCATE);
	commentFont_ = CreateFontIndirect(&lf);
}

TextService::~TextService(void) {
	if (client_) {
		closeClient();
	}

	if(popupMenu_)
		::DestroyMenu(popupMenu_);

	destroyCandidateWindow();

	if(messageWindow_)
		hideMessage();

	if(font_)
		::DeleteObject(font_);
	if(commentFont_)
		::DeleteObject(commentFont_);
}

// virtual
void TextService::onActivate() {
	std::wostringstream log;
	log << L"[onActivate] exe=" << processBaseName(currentProcessPath())
	    << L" flags=0x" << std::hex << activateFlags() << std::dec
	    << L" keyboard_open=" << boolText(isKeyboardOpened())
	    << L" is_ui_less=" << boolText(isUiLess())
	    << L" effective_ui_less=" << boolText(effectiveUiLess())
	    << L" auto_ui_less=" << boolText(autoUiLessOverride_)
	    << L" inline_preedit=" << boolText(inlinePreedit_)
	    << L" effective_inline_preedit=" << boolText(effectiveInlinePreedit())
	    << L" auto_inline_preedit_disabled=" << boolText(autoInlinePreeditDisabled_)
	    << L" auto_disable_tsf_candidate_ui=" << boolText(autoDisableTsfCandidateUi_)
	    << L" dummy_anchor_compat=" << boolText(autoDummyAnchorCompat_)
	    << L" manual_ui_less=" << boolText(manualUiLessOverride_)
	    << L" " << foregroundWindowSummary();
	logDebug(log.str());
	ensureClientForCurrentProfile(L"onActivate");
	// AppContainer 进程：表里已有按钮时（未经过 Deactivate 的再激活）推一次；
	// 按钮随 daemon 回包异步重建的场景由 updateLanguageButtons 末尾的推送覆盖。
	pushLangBarUpdateForIndicator(L"onActivate");
}

// virtual
void TextService::onDeactivate() {
	logDebug(L"[onDeactivate] exe=" + processBaseName(currentProcessPath()) + L" " + foregroundWindowSummary());
	if(client_) {
		closeClient();
	}
	// bug#21：语言栏按钮在 TextService 反激活时才彻底清空（RemoveItem+释放）。
	// 不能早于此——Client 随焦点切换反复创建销毁，若按钮跟着 Client 走就会
	// 被"莫名其妙"摘掉；也不能晚于此——按钮持有 ComPtr<TextService>，
	// 不清空就成引用环，线程退出时整张图永不析构（每线程泄漏一份）。
	// 重新激活时由 onActivate 响应里的 addButton 全套重建。
	const int clearedButtons = langBarButtonCount();
	clearLangBarButtons();
	langBarButtonsById_.clear();
	// 只有按钮表非空时才留痕（无按钮的反激活是常态，不记录——
	// 否则每次焦点切换都写一行，日志变成噪声）。
	if (clearedButtons > 0) {
		appendRpcGuardLog(L"[langbar] deactivated, cleared buttons n=" +
		                  std::to_wstring(clearedButtons));
	}
}

// virtual
void TextService::onFocus() {
}

// virtual
void TextService::onSetFocus() {
	std::wostringstream log;
	log << L"[onSetFocus] exe=" << processBaseName(currentProcessPath())
		<< L" showing_candidates=" << boolText(showingCandidates_)
		<< L" pending_candidate_recovery=" << boolText(pendingCandidateRecovery_)
		<< L" " << foregroundWindowSummary();
	logDebug(log.str());
}

// virtual
void TextService::onKillFocus() {
	std::wostringstream log;
	log << L"[onKillFocus] exe=" << processBaseName(currentProcessPath())
		<< L" showing_candidates=" << boolText(showingCandidates_)
		<< L" pending_candidate_recovery=" << boolText(pendingCandidateRecovery_)
		<< L" " << foregroundWindowSummary();
	logDebug(log.str());
}

// virtual
void TextService::onSetThreadFocus() {
	std::wostringstream log;
	log << L"[onSetThreadFocus] exe=" << processBaseName(currentProcessPath())
	    << L" keyboard_open=" << boolText(isKeyboardOpened())
	    << L" effective_ui_less=" << boolText(effectiveUiLess())
	    << L" showing_candidates=" << boolText(showingCandidates_)
	    << L" pending_candidate_recovery=" << boolText(pendingCandidateRecovery_)
	    << L" " << foregroundWindowSummary();
	logDebug(log.str());
	dumpLangBarState(L"onSetThreadFocus");
	ensureClientForCurrentProfile(L"onSetThreadFocus");
	// AppContainer 进程：焦点回到本线程且按钮还在表里时推一次更新，
	// 否则输入指示器不拉取、任务栏"中"图标消失（便笺实证 2026-11-06）。
	pushLangBarUpdateForIndicator(L"onSetThreadFocus");
}


// virtual
void TextService::onKillThreadFocus() {
	std::wostringstream log;
	log << L"[onKillThreadFocus] exe=" << processBaseName(currentProcessPath())
		<< L" showing_candidates=" << boolText(showingCandidates_)
		<< L" pending_candidate_recovery=" << boolText(pendingCandidateRecovery_)
		<< L" " << foregroundWindowSummary();
	logDebug(log.str());
	// 用户词典学习（2026-11-02）：切走焦点=导出学习快照的安全时机之一
	//（内部查无组字才动手 + 20s 防抖）。
	if (client_ != nullptr) {
		client_->scheduleUserDbExport(/*checkComposition=*/true);
	}
	// 切走应用（焦点线程变了，含切到其他程序）：候选窗是无激活弹出窗，
	// 不隐藏就会浮在其他应用之上（用户 2026-10-20 实报"候选窗浮到最前面"）。
	// 组字状态不动，回到本应用继续打字时后端状态会重新显示候选。
	if (showingCandidates_ || pendingCandidateRecovery_) {
		hideCandidates();
	}
}

// virtual
bool TextService::filterKeyDown(Ime::KeyEvent& keyEvent) {
	logDebug(L"[filterKeyDown] " + keyEventSummary(keyEvent) +
		L" client=" + boolText(client_ != nullptr) +
		L" keyboard_open=" + boolText(isKeyboardOpened()) +
		L" effective_ui_less=" + boolText(effectiveUiLess()));
	// if (keyEvent.isKeyToggled(VK_CAPITAL))
	//	return true;
	if (!client_ && !ensureClientForCurrentProfile(L"filterKeyDown")) {
		if (isOrdinaryPrintableKey(keyEvent)) {
			// 客户端建不起来也不能吃键（2026-10-30）：直通，字母以英文上屏并留痕。
			appendRpcGuardLog(L"[filterKeyDown] client not ready; pass printable key through vk=" +
				std::to_wstring(keyEvent.keyCode()) + L" char=" + std::to_wstring(keyEvent.charCode()));
			return false;
		}
		return false;
	}
	try {
		bool sehCaught = false;
		const bool result = callClientFilterKeyDown(client_.get(), keyEvent, sehCaught);
		if (sehCaught) {
			logDebug(L"[filterKeyDown] caught SEH exception from client");
			closeClient();
		}
		return result;
	}
	catch (...) {
		logDebug(L"[filterKeyDown] caught exception from client");
		closeClient();
		return false;
	}
}

// virtual
bool TextService::onKeyDown(Ime::KeyEvent& keyEvent, Ime::EditSession* session) {
	logDebug(L"[onKeyDown] " + keyEventSummary(keyEvent) +
		L" client=" + boolText(client_ != nullptr));
	//if (keyEvent.isKeyToggled(VK_CAPITAL))
	//	return true;
	if (!client_)
		return false;
	try {
		bool sehCaught = false;
		const bool result = callClientOnKeyDown(client_.get(), keyEvent, session, sehCaught);
		if (sehCaught) {
			logDebug(L"[onKeyDown] caught SEH exception from client");
			closeClient();
		}
		return result;
	}
	catch (...) {
		logDebug(L"[onKeyDown] caught exception from client");
		closeClient();
		return false;
	}
}

// virtual
bool TextService::filterKeyUp(Ime::KeyEvent& keyEvent) {
	logDebug(L"[filterKeyUp] " + keyEventSummary(keyEvent) +
		L" client=" + boolText(client_ != nullptr));
	if(!client_)
		return false;
	try {
		bool sehCaught = false;
		const bool result = callClientFilterKeyUp(client_.get(), keyEvent, sehCaught);
		if (sehCaught) {
			logDebug(L"[filterKeyUp] caught SEH exception from client");
			closeClient();
		}
		return result;
	}
	catch (...) {
		logDebug(L"[filterKeyUp] caught exception from client");
		closeClient();
		return false;
	}
}

// virtual
bool TextService::onKeyUp(Ime::KeyEvent& keyEvent, Ime::EditSession* session) {
	logDebug(L"[onKeyUp] " + keyEventSummary(keyEvent) +
		L" client=" + boolText(client_ != nullptr));
	if(!client_)
		return false;
	try {
		bool sehCaught = false;
		const bool result = callClientOnKeyUp(client_.get(), keyEvent, session, sehCaught);
		if (sehCaught) {
			logDebug(L"[onKeyUp] caught SEH exception from client");
			closeClient();
		}
		return result;
	}
	catch (...) {
		logDebug(L"[onKeyUp] caught exception from client");
		closeClient();
		return false;
	}
}

bool TextService::highlightCandidate(int index) {
	if (!client_)
		return false;
	return client_->highlightCandidate(index);
}

bool TextService::selectCandidate(int index) {
	if (!client_)
		return false;
	return client_->selectCandidate(index);
}

bool TextService::changeCandidatePage(bool backward) {
	if (!client_)
		return false;
	return client_->changePage(backward);
}

// virtual
bool TextService::onPreservedKey(const GUID& guid) {
	if(!client_)
		return false;
	// some preserved keys registered in ctor are pressed
	return client_->onPreservedKey(guid);
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext* pContext, REFGUID rguid, BOOL* pfEaten) {
	if (pfEaten == nullptr) {
		return S_OK;
	}
	*pfEaten = FALSE;
	if (!client_ || pContext == nullptr || isKeyboardDisabled(pContext) || !isKeyboardOpened()) {
		return S_OK;
	}

	HRESULT sessionResult = E_FAIL;
	bool sehCaught = false;
	auto session = Ime::ComPtr<Ime::EditSession>::make(
		pContext,
		[&](Ime::EditSession* session, TfEditCookie cookie) {
			*pfEaten = callClientOnPreservedKey(client_.get(), rguid, session, sehCaught);
		}
	);
	pContext->RequestEditSession(clientId(), session, TF_ES_SYNC | TF_ES_READWRITE, &sessionResult);
	if (sehCaught) {
		logDebug(L"[onPreservedKey] SEH caught while handling preserved key");
		*pfEaten = FALSE;
	}
	if (FAILED(sessionResult)) {
		logDebug(L"[onPreservedKey] RequestEditSession failed hr=" + std::to_wstring(static_cast<long>(sessionResult)));
		*pfEaten = onPreservedKey(rguid);
	}
	return S_OK;
}


// virtual
bool TextService::onCommand(UINT id, CommandType type) {
	if(!client_)
		return false;
	return client_->onCommand(id, type);
}


// called when a language bar button needs a menu
// virtual
bool TextService::onMenu(LangBarButton* btn, ITfMenu* pMenu) {
	if (client_ != nullptr) {
		return client_->onMenu(btn, pMenu);
	}
	return false;
}

// called when a language bar button needs a menu
// virtual
HMENU TextService::onMenu(LangBarButton* btn) {
	if (client_ != nullptr) {
		return client_->onMenu(btn);
	}
	return NULL;
}


// virtual
void TextService::onCompartmentChanged(const GUID& key) {
	Ime::TextService::onCompartmentChanged(key);
	if(client_)
		client_->onCompartmentChanged(key);
}

// called when the keyboard is opened or closed
// virtual
void TextService::onKeyboardStatusChanged(bool opened) {
	Ime::TextService::onKeyboardStatusChanged(opened);
	if(client_)
		client_->onKeyboardStatusChanged(opened);
	if(opened) { // keyboard is opened
	}
	else { // keyboard is closed
		if(isComposing()) {
			// end current composition if needed
			if(auto context = currentContext()) {
				endComposition(context);
			}
		}
		if(showingCandidates()) // disable candidate window if it's opened
			hideCandidates();
		hideMessage(); // hide message window, if there's any
	}
}

// called just before current composition is terminated for doing cleanup.
// if forced is true, the composition is terminated by others, such as
// the input focus is grabbed by another application.
// if forced is false, the composition is terminated gracefully by endComposition().
// virtual
void TextService::onCompositionStarted() {
	// 组字开始处（startComposition 顶部、任何 TSF 编辑会话之前）判定一次：
	// 此时焦点窗口就是宿主，GetFocus + ImmGetContext 与 70ms 门槛同一套检测。
	// 缓存整轮，避免组字中途焦点变化导致判定翻转。
	imeHostUsesImm_ = Ime::focusWindowHasImmContext();
	hasFirstProvisionalTop_ = false;
	firstProvisionalTop_ = 0;
	pendingCandidateShow_ = false;
	hasLastProvisionalRect_ = false;
	stopCandidateShowFallbackTimer();
}

// virtual
void TextService::onCompositionTerminated(bool forced) {
	stopCandidateShowFallbackTimer();
	pendingCandidateShow_ = false;
	hasLastProvisionalRect_ = false;
	hasFirstProvisionalTop_ = false;
	imeHostUsesImm_ = false;
	// we do special handling here for forced composition termination.
	if (!forced && suppressNextCompositionTerminatedNotification_) {
		suppressNextCompositionTerminatedNotification_ = false;
		return;
	}
	if(forced) {
		const bool shouldPreserveCandidateRecovery =
			showingCandidates_ || !candidatePreedit_.empty() || !candidates_.empty();
		std::wostringstream log;
		log << L"[onCompositionTerminated] forced=true"
			<< L" showing_candidates=" << boolText(showingCandidates_)
			<< L" candidate_count=" << candidates_.size()
			<< L" preedit_len=" << candidatePreedit_.length()
			<< L" preserve_candidate_recovery=" << boolText(shouldPreserveCandidateRecovery);
		logDebug(log.str());
		// we're still editing our composition and have something in the preedit buffer.
		// however, some other applications grabs the focus and force us to terminate
		// our composition.
		if (showingCandidates()) // disable candidate window if it's opened
			hideCandidates(shouldPreserveCandidateRecovery);
		hideMessage(); // hide message window, if there's any
	}
	else {
		logDebug(L"[onCompositionTerminated] forced=false");
	}
	if(client_)
		client_->onCompositionTerminated(forced);
}

void TextService::onLangProfileActivated(REFIID lang) {
	logDebug(L"[onLangProfileActivated] profile=" + guidToString(lang) +
		L" exe=" + processBaseName(currentProcessPath()) +
		L" " + foregroundWindowSummary());
	currentLangProfile_ = lang;
	// Sometimes, Windows does not deactivate the old language profile before
	// activating the new one. So here we do it by ourselves.
	// If a new profile is activated, but there is an old one remaining active,
	// deactive it first.
	if (client_ != nullptr)
		closeClient();

	// create a new client connection to the input method server for the language profile
	try {
		client_ = std::make_unique<Client>(this, lang);
		client_->onActivate();
	}
	catch (...) {
		logDebug(L"[onLangProfileActivated] caught exception while creating client");
		closeClient();
	}
}

void TextService::onLangProfileDeactivated(REFIID lang) {
	logDebug(L"[onLangProfileDeactivated] profile=" + guidToString(lang) +
		L" exe=" + processBaseName(currentProcessPath()) +
		L" " + foregroundWindowSummary());
	closeClient();
	if (::IsEqualGUID(currentLangProfile_, lang)) {
		currentLangProfile_ = GUID_NULL;
	}
}

void TextService::onLayoutChange(ITfContext* context, TfLayoutCode code, ITfContextView* view) {
	if (code != TF_LC_CHANGE || !context || !hasCandidateWindow()) {
		return;
	}

	auto editSession = Ime::ComPtr<Ime::EditSession>::make(
		Ime::ComPtr<ITfContext>(context),
		[this](Ime::EditSession* session, TfEditCookie cookie) {
			updateCandidatesWindow(session);
			updateMessageWindow(session);
		},
		// 本会话以 TF_ES_READ 请求，只做定位查询；inputRectFresh 里创建
		// dummy anchor 需要写 composition range，必须显式跳过，避免在只读
		// 会话里尝试 SetText。
		/*allowWrite=*/false
	);

	HRESULT sessionResult = E_FAIL;
	context->RequestEditSession(clientId(), editSession, TF_ES_ASYNCDONTCARE | TF_ES_READ, &sessionResult);

	std::wostringstream log;
	log << L"[onLayoutChange] code=" << code
		<< L" requested=" << boolText(SUCCEEDED(sessionResult))
		<< L" has_candidate_window=" << boolText(hasCandidateWindow());
	logDebug(log.str());
}

bool TextService::ensureCandidateWindowValid(const wchar_t* reason) {
	if (!candidateWindow_) {
		return false;
	}
	if (candidateWindow_->isWindow()) {
		return true;
	}

	std::wostringstream log;
	log << L"[TextService::" << reason << L"] candidate window hwnd invalid; recreating";
	appendCandidateWindowLog(log.str());

	if (validCandidateListElementId_) {
		auto elementMgr = Ime::ComPtr<ITfUIElementMgr>::queryFrom(threadMgr());
		if (elementMgr) {
			elementMgr->EndUIElement(candidateListElementId_);
		}
		candidateListElementId_ = 0;
		validCandidateListElementId_ = false;
	}

	candidateWindow_ = nullptr;
	// 旧 HWND 已死，挂在它上面的兜底定时器随之失效。
	stopCandidateShowFallbackTimer();
	invalidateCandidateUiCache();
	return false;
}

void TextService::createCandidateWindow(Ime::EditSession* session) {
	if (!tsfCandidateUiEnabled()) {
		appendCandidateWindowLog(L"[TextService::createCandidateWindow] skipped by process policy");
		return;
	}
	ensureCandidateWindowValid(L"createCandidateWindow");
	if (!candidateWindow_) {
		appendCandidateWindowLog(L"[TextService::createCandidateWindow] creating");
		shouldShowCandidateWindowUI_ = !effectiveUiLess();
		candidateWindow_ = new Moqi::CandidateWindow(this, session); // assigning to smart ptr also inrease ref count
		candidateWindow_->Release();  // decrease ref count caused by new
		candidateWindowPlaced_ = false;
		stopCandidateShowFallbackTimer();

		candidateWindow_->setFont(font_);
		candidateWindow_->setCommentFont(commentFont_);
		candidateWindow_->setBackgroundColor(candBackgroundColor_);
		candidateWindow_->setHighlightColor(candHighlightColor_);
		candidateWindow_->setTextColor(candTextColor_);
		candidateWindow_->setHighlightTextColor(candHighlightTextColor_);
		candidateWindow_->setPreeditText(effectiveInlinePreedit() ? L"" : candidatePreedit_);
		candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
		auto elementMgr = Ime::ComPtr<ITfUIElementMgr>::queryFrom(threadMgr());
		if (elementMgr) {
			BOOL pbShow = shouldShowCandidateWindowUI_ ? TRUE : FALSE;
			if (validCandidateListElementId_ =
				(elementMgr->BeginUIElement(candidateWindow_, &pbShow, &candidateListElementId_) == S_OK)) {
				shouldShowCandidateWindowUI_ = !effectiveUiLess() && pbShow != FALSE;
				std::wostringstream log;
				log << L"[TextService::createCandidateWindow] BeginUIElement success pbShow=" << pbShow
					<< L" elementId=" << candidateListElementId_;
				appendCandidateWindowLog(log.str());
			}
			else {
				appendCandidateWindowLog(L"[TextService::createCandidateWindow] BeginUIElement failed");
			}
		}
		else {
			appendCandidateWindowLog(L"[TextService::createCandidateWindow] elementMgr unavailable");
		}
		// 不在这里 Show：窗口尚未定位（在 (0,0)），由调用方在定位后显示。
		if (!shouldShowCandidateWindowUI_) {
			appendCandidateWindowLog(L"[TextService::createCandidateWindow] candidate window suppressed by UI-less host");
		}
	}
}

void TextService::destroyCandidateWindow() {
	stopCandidateFocusWatchdog();
	clearPendingCandidateShow();
	if (validCandidateListElementId_) {
		auto elementMgr = Ime::ComPtr<ITfUIElementMgr>::queryFrom(threadMgr());
		if (elementMgr) {
			elementMgr->EndUIElement(candidateListElementId_);
		}
		candidateListElementId_ = 0;
		validCandidateListElementId_ = false;
	}
	if (candidateWindow_) {
		candidateWindow_->setPreeditText(L"");
		candidateWindow_->Show(FALSE);
		candidateWindow_ = nullptr;
		appendCandidateWindowLog(L"[TextService::destroyCandidateWindow] destroyed");
	}
	showingCandidates_ = false;
	pendingCandidateRecovery_ = false;
	candidatePreedit_.clear();
	candidatePreeditCursor_ = 0;
	invalidateCandidateUiCache();
}

void TextService::updateCandidates(Ime::EditSession* session) {
	if (!tsfCandidateUiEnabled()) {
		appendCandidateWindowLog(L"[TextService::updateCandidates] skipped by process policy");
		return;
	}
	createCandidateWindow(session);
	if (!candidateWindow_) {
		return;
	}
	candidateWindow_->syncOwner(session);

	applyCandidateAppearanceNow();

	const std::wstring renderedPreedit = effectiveInlinePreedit() ? L"" : candidatePreedit_;
	const bool contentChanged = !isCandidateContentApplied(renderedPreedit);
	if (contentChanged) {
		candidateWindow_->beginUpdate();
		candidateWindow_->clear();
		candidateWindow_->setUseCursor(candUseCursor_);
		candidateWindow_->setCandPerRow(candPerRow_);
		candidateWindow_->setCandSpacing(candSpacing_);
		candidateWindow_->setBackgroundColor(candBackgroundColor_);
		candidateWindow_->setHighlightColor(candHighlightColor_);
		candidateWindow_->setTextColor(candTextColor_);
		candidateWindow_->setHighlightTextColor(candHighlightTextColor_);
		candidateWindow_->setCommentColor(candCommentColor_);
		candidateWindow_->setCommentHighlightColor(candCommentHighlightColor_);
		candidateWindow_->setPreeditText(renderedPreedit);
		candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);

		// the items in the candidate list should not exist the
		// number of available keys used to select them.
		assert(candidates_.size() <= selKeys_.size());
		{
			// 2026-11-01 序号取证：首候选标签缺 "1" 的现场数据。
			std::wstring keysDump;
			for (size_t k = 0; k < selKeys_.size() && k < 10; ++k) {
				keysDump += L"U+";
				wchar_t buf[8] = {};
				swprintf_s(buf, L"%04X ", static_cast<unsigned int>(selKeys_[k]));
				keysDump += buf;
			}
			appendRpcTraceLog(L"[selKeysState] size=" +
			                  std::to_wstring(selKeys_.size()) + L" [" +
			                  keysDump + L"]");
		}
		for (int i = 0; i < candidates_.size(); ++i) {
			candidateWindow_->add(candidates_[i], selKeys_[i]);
		}
		candidateWindow_->endUpdate();
		markCandidateContentApplied(renderedPreedit);
		hasAppliedCandidateCursor_ = false;
	}

	const bool moved = moveCandidateWindowToInputRect(
		session, L"updateCandidates", true);

	if (showingCandidates_) {
		if (!pendingCandidateShow_) {
			showCandidateWindowNow();
		} else if (moved && !candidates_.empty()) {
			// 候选已清空（上屏/取消）时不解除挂起：紧接着的 hideCandidates 会
			// 隐藏，这里 Show 会闪一个空窗。
			maybeShowPendingCandidateWindow();
		}
		startCandidateFocusWatchdog();
		if (Ime::isTraceLoggingEnabled()) {
			std::wostringstream log;
			log << L"[TextService::updateCandidates] ensured visibility should_show_ui="
				<< boolText(shouldShowCandidateWindowUI_)
				<< L" pending_show=" << boolText(pendingCandidateShow_);
			appendCandidateWindowLog(log.str());
		}
	}

	if (contentChanged && validCandidateListElementId_) {
		auto elementMgr = Ime::ComPtr<ITfUIElementMgr>::queryFrom(threadMgr());
		if (elementMgr) {
			elementMgr->UpdateUIElement(candidateListElementId_);
		}
	}

}

void TextService::updateCandidatesWindow(Ime::EditSession* session) {
    if (!tsfCandidateUiEnabled()) {
        return;
    }
    ensureCandidateWindowValid(L"updateCandidatesWindow");
    if (candidateWindow_) {
        candidateWindow_->syncOwner(session);
		const bool moved = moveCandidateWindowToInputRect(
			session, L"updateCandidatesWindow", true);
		if (moved) {
			maybeShowPendingCandidateWindow();
		}
    }
}

void TextService::refreshCandidates() {
	if (!tsfCandidateUiEnabled()) {
		return;
	}
	if (validCandidateListElementId_) {
		auto elementMgr = Ime::ComPtr<ITfUIElementMgr>::queryFrom(threadMgr());
		if (elementMgr) {
			elementMgr->UpdateUIElement(candidateListElementId_);
		}
	}
}

bool TextService::setCandidateCursor(int cursor) {
	if (!tsfCandidateUiEnabled()) {
		return false;
	}
	if (candidateWindow_) {
		if (hasAppliedCandidateCursor_ && appliedCandidateCursor_ == cursor) {
			return false;
		}
		candidateWindow_->setCurrentSel(cursor);
		appliedCandidateCursor_ = cursor;
		hasAppliedCandidateCursor_ = true;
		return true;
	}
	return false;
}

void TextService::invalidateCandidateUiCache() {
	appliedCandidates_.clear();
	appliedSelKeys_.clear();
	appliedCandidatePreedit_.clear();
	hasAppliedCandidateContent_ = false;
	hasAppliedCandidateCursor_ = false;
	appliedCandidateCursor_ = 0;
	hasLastCandidateWindowPos_ = false;
	lastCandidateWindowPos_ = {0, 0};
	lastCandidateWindowMoveTick_ = 0;
}

bool TextService::isCandidateContentApplied(const std::wstring& renderedPreedit) const {
	return hasAppliedCandidateContent_ &&
		appliedCandidatePreedit_ == renderedPreedit &&
		appliedCandidates_ == candidates_ &&
		appliedSelKeys_ == selKeys_;
}

void TextService::markCandidateContentApplied(const std::wstring& renderedPreedit) {
	appliedCandidatePreedit_ = renderedPreedit;
	appliedCandidates_ = candidates_;
	appliedSelKeys_ = selKeys_;
	hasAppliedCandidateContent_ = true;
}

// CUAS 非行内组字宿主（Win10 记事本等 EDIT 控件）把组字串画在本线程的
// "MSCTFIME Composition"/"MSCTFIME UI" 浮窗里；该浮窗底部比系统插入符行
// 底低约 2px（2026-10-21 实测：插入符行 228..249，同行浮窗 bottom=251），
// 虚线正画在浮窗底部的这条下延里。候选窗贴着插入符 bottom 落，上沿刚好
// 盖掉虚线（用户实报"记事本看不到虚线，看上去是候选窗口挡住了"）。
// 行内组字宿主（Electron、Win11 记事本）没有这个浮窗——取不到就保持
// 原锚点，行为不变。
struct CuasCompositionLookup {
	int lineTop = 0;          // 插入符行 top，用于挑同行的那一个浮窗
	int lineTolerance = 0;    // 允许的 |浮窗 top - 行 top| 上界（防陈旧浮窗）
	RECT rect{};
	bool found = false;
};

BOOL CALLBACK findCuasCompositionWindow(HWND hwnd, LPARAM lp) {
	CuasCompositionLookup* lookup = reinterpret_cast<CuasCompositionLookup*>(lp);
	wchar_t className[48] = {};
	if (::GetClassNameW(hwnd, className, 48) == 0) {
		return TRUE;
	}
	if (wcscmp(className, L"MSCTFIME Composition") != 0 &&
		wcscmp(className, L"MSCTFIME UI") != 0) {
		return TRUE;
	}
	if (!::IsWindowVisible(hwnd)) {
		return TRUE;
	}
	RECT rect{};
	if (!::GetWindowRect(hwnd, &rect)) {
		return TRUE;
	}
	if (rect.right <= rect.left || rect.bottom <= rect.top) {
		return TRUE;
	}
	const int topDistance = rect.top > lookup->lineTop
		? rect.top - lookup->lineTop
		: lookup->lineTop - rect.top;
	if (topDistance > lookup->lineTolerance) {
		return TRUE;
	}
	if (!lookup->found || topDistance < lookup->lineTolerance) {
		lookup->rect = rect;
		lookup->found = true;
		lookup->lineTolerance = topDistance;
	}
	return TRUE;
}

// 返回本线程 CUAS 组字浮窗的矩形；只接受与插入符同行的浮窗（陈旧浮窗
// 会把候选窗拽去别的行）。找不到返回 false。
bool cuasCompositionWindowRect(const RECT& textRect, RECT* rect) {
	const int lineHeight = textRect.bottom - textRect.top;
	CuasCompositionLookup lookup;
	lookup.lineTop = textRect.top;
	lookup.lineTolerance = (lineHeight > 0 ? lineHeight : 24) * 2 + 8;
	::EnumThreadWindows(::GetCurrentThreadId(), findCuasCompositionWindow,
		reinterpret_cast<LPARAM>(&lookup));
	if (!lookup.found) {
		return false;
	}
	*rect = lookup.rect;
	return true;
}

// 组字浮窗底部到候选窗顶的间距：0 = 候选窗顶正好贴住浮窗底边（浮窗
// 最后一行像素之下），不盖虚线也没有多余缝隙。初版 +2px 用户实测偏远
// （"可以再调近一点"，2026-10-21 定档）。
constexpr int kCuasCompositionGapPx = 0;

bool TextService::moveCandidateWindowToInputRect(Ime::EditSession* session, const wchar_t* reason, bool throttleSamePosition) {
	if (!candidateWindow_) {
		return false;
	}

	RECT textRect;
	Ime::TextService::InputRectInfo rectInfo;
	// get the position of composition area from TSF. inputRect 内部已有
	// 三级取数（真插入符 / TSF 矩形 / 同组字 last-good）；取不到可信矩形
	// 时这一帧不动——任何猜测坐标（焦点窗矩形、废 caret 换算）都会把候选
	// 窗送到左上角之类错误位置，不动永远比乱动正确。
	if (!inputRect(session, &textRect, &rectInfo)) {
		std::wstring tag = L"[TextService::";
		tag += reason;
		tag += L"] inputRect unavailable; keeping last position";
		appendCandidateWindowLog(tag);
		return false;
	}

	const bool provisional =
		rectInfo.state == Ime::TextService::InputRectState::Provisional;
	const bool fromRealCaret = rectInfo.fromRealCaret;
	if (provisional) {
		// 兜底只使用这个缓存；不再发会触发 70ms capture 的 inputRect。
		lastProvisionalRect_ = textRect;
		hasLastProvisionalRect_ = true;
	}
	if (provisional && !hasFirstProvisionalTop_) {
		firstProvisionalTop_ = textRect.top;
		hasFirstProvisionalTop_ = true;
	}
	const bool firstPlacement = !hasLastCommittedAnchor_ || !candidateWindowPlaced_;
	const bool topChanged =
		hasFirstProvisionalTop_ && textRect.top != firstProvisionalTop_;
	const Moqi::CandidateMoveInput moveInput{
		imeHostUsesImm_,
		fromRealCaret,
		!provisional,
		firstPlacement,
		topChanged,
	};
	const Moqi::CandidateMoveDecision moveDecision =
		Moqi::decideCandidateMove(moveInput);
	if (moveDecision.action == Moqi::CandidateMoveAction::Skip) {
		if (Ime::isTraceLoggingEnabled()) {
			std::wostringstream log;
			log << L"[TextService::" << reason
				<< L"] skip move: " << moveDecision.reason
				<< L" rect=(" << textRect.left << L"," << textRect.top
				<< L"," << textRect.right << L"," << textRect.bottom << L")";
			appendCandidateWindowLog(log.str());
		}
		return false;
	}

	return applyCandidateWindowPosition(
		textRect, reason, throttleSamePosition,
		!provisional && isComposing());
}

bool TextService::applyCandidateWindowPosition(const RECT& textRect,
											   const wchar_t* reason,
											   bool throttleSamePosition,
											   bool updateAnchor) {
	if (!candidateWindow_) {
		return false;
	}
	POINT nextPos{textRect.left, textRect.bottom};
	RECT compositionRect{};
	if (cuasCompositionWindowRect(textRect, &compositionRect) &&
		compositionRect.bottom + kCuasCompositionGapPx > nextPos.y) {
		nextPos.y = compositionRect.bottom + kCuasCompositionGapPx;
	}
	// 节流前先做一次廉价比较，命中 50ms 同位置窗口时再按当前窗口尺寸钳边并
	// 复比：窗口刚被内容撑大（贴边时需要翻到上方/左移）时钳边后的位置与上次
	// 不同，不会被节流吞掉；位置没变则省掉钳边的 Win32 取数。
	const ULONGLONG now = ::GetTickCount64();
	const auto samePos = [&](POINT pos) {
		return lastCandidateWindowPos_.x == pos.x && lastCandidateWindowPos_.y == pos.y;
	};
	candidateWindowPlaced_ = true;
	if (updateAnchor) {
		hasLastCommittedAnchor_ = true;
	}
	if (throttleSamePosition && hasLastCandidateWindowPos_ && samePos(nextPos) &&
		now - lastCandidateWindowMoveTick_ < kCandidateWindowMoveThrottleMs) {
		clampCandidateWindowAnchor(candidateWindow_->hwnd(), textRect, &nextPos);
		if (samePos(nextPos)) {
			return false;
		}
	} else {
		clampCandidateWindowAnchor(candidateWindow_->hwnd(), textRect, &nextPos);
	}

	candidateWindow_->move(nextPos.x, nextPos.y);
	checkCandidateWindowDpiChanged();
	hasLastCandidateWindowPos_ = true;
	lastCandidateWindowPos_ = nextPos;
	lastCandidateWindowMoveTick_ = now;

	std::wostringstream log;
	log << L"[TextService::" << reason << L"] moved left=" << nextPos.x
		<< L" bottom=" << nextPos.y;
	if (compositionRect.bottom > 0 || compositionRect.top > 0) {
		log << L" cuas_rect=(" << compositionRect.left << L"," << compositionRect.top
			<< L"," << compositionRect.right << L"," << compositionRect.bottom << L")";
	}
	appendCandidateWindowLog(log.str());
	return true;
}

// show candidate list window
void TextService::showCandidates(Ime::EditSession* session) {
	if (!tsfCandidateUiEnabled()) {
		showingCandidates_ = true;
		pendingCandidateRecovery_ = false;
		appendCandidateWindowLog(L"[TextService::showCandidates] skipped by process policy");
		return;
	}
	// NOTE: in Windows 8 store apps, candidate window should be owned by
	// composition window, which can be returned by TextService::compositionWindow().
	// Otherwise, the candidate window cannot be shown.
	// Ime::CandidateWindow handles this internally. If you create your own
	// candidate window, you need to call TextService::isImmersive() to check
	// if we're in a Windows store app. If isImmersive() returns true,
	// The candidate window created should be a child window of the composition window.
	// Please see Ime::CandidateWindow::CandidateWindow() for an example.
	createCandidateWindow(session);
	if (candidateWindow_) {
		candidateWindow_->syncOwner(session);
		checkCandidateWindowDpiChanged();
		const bool wasVisible = candidateWindow_->isVisible();
		if (!imeHostUsesImm_ || wasVisible || !shouldShowCandidateWindowUI_) {
			// 原生 TSF 宿主立即 Show、照常 move；连续组字未隐藏的 IMM 宿主
			// 也不隐藏再显示。
			showCandidateWindowNow();
		} else {
			// 本轮隐藏：先尝试可信位置；没有则挂起 Show，等换行/capture/兜底。
			pendingCandidateShow_ = true;
			if (moveCandidateWindowToInputRect(session, L"showCandidates", false)) {
				maybeShowPendingCandidateWindow();
			} else {
				startCandidateShowFallbackTimer();
			}
		}
	}
	showingCandidates_ = true;
	pendingCandidateRecovery_ = false;
	startCandidateFocusWatchdog();
	appendCandidateWindowLog(L"[TextService::showCandidates] shown");
}

// hide candidate list window
void TextService::hideCandidates(bool preserveRecoveryState) {
	stopCandidateFocusWatchdog();
	clearPendingCandidateShow();
	hasLastProvisionalRect_ = false;
	if (!tsfCandidateUiEnabled()) {
		showingCandidates_ = false;
		pendingCandidateRecovery_ = preserveRecoveryState;
		appendCandidateWindowLog(L"[TextService::hideCandidates] skipped by process policy");
		return;
	}
	if (ensureCandidateWindowValid(L"hideCandidates")) {
		candidateWindow_->setPreeditText(L"");
		candidateWindow_->Show(FALSE);
		candidateWindow_->clear();
	}
	invalidateCandidateUiCache();
	showingCandidates_ = false;
	pendingCandidateRecovery_ = preserveRecoveryState;
	std::wostringstream log;
	log << L"[TextService::hideCandidates] hidden preserve_recovery="
		<< boolText(preserveRecoveryState);
	appendCandidateWindowLog(log.str());
}

// 候选窗“前台看门狗”：TSF 的 onKillThreadFocus 要等 TSF 管理器派发，实测比真实的
// 前台切换晚 90~115ms（2026-10-20 采样 5 次：前台切换→回调 94~113ms，回调→隐藏 2ms）。
// 宿主自己的窗口通常立刻变灰，候选窗多停留的这 ~100ms 就显得“隐藏慢半拍”。
// 所以候选窗显示期间每 30ms 看一眼前台窗口：只要前台属于别的线程就立刻隐藏，
// 不再等 TSF 通知；onKillThreadFocus 仍然保留，作为兜底。
static const UINT_PTR kCandidateFocusWatchdogTimerId = 2;
static const UINT kCandidateFocusWatchdogIntervalMs = 30;

void TextService::startCandidateFocusWatchdog() {
	if (!candidateWindow_ || candidateFocusWatchdogTimerId_) {
		return;
	}
	candidateFocusWatchdogTimerId_ = ::SetTimer(
		candidateWindow_->hwnd(),
		kCandidateFocusWatchdogTimerId,
		kCandidateFocusWatchdogIntervalMs,
		(TIMERPROC)TextService::onCandidateFocusWatchdog);
}

void TextService::stopCandidateFocusWatchdog() {
	if (candidateFocusWatchdogTimerId_ && candidateWindow_) {
		::KillTimer(candidateWindow_->hwnd(), candidateFocusWatchdogTimerId_);
	}
	candidateFocusWatchdogTimerId_ = 0;
}

void TextService::checkCandidateFocus() {
	if (!showingCandidates_ || !candidateWindow_) {
		return;
	}
	const HWND foreground = ::GetForegroundWindow();
	if (!foreground) {
		// 切换瞬间 GetForegroundWindow 会短暂返回 0（实测约 30ms），无法判定，下一拍再看
		return;
	}
	if (foreground == candidateWindow_->hwnd()) {
		return;
	}
	const DWORD foregroundThread = ::GetWindowThreadProcessId(foreground, nullptr);
	if (foregroundThread == ::GetCurrentThreadId()) {
		return;
	}
	// UWP 宿主（便笺等）顶层窗口在 ApplicationFrameHost 的兄弟线程甚至兄弟
	// 进程里，组字线程里 GetForegroundWindow() 永远不是本线程——只看线程会把
	// 候选窗在每次显示后 ~30ms 内误杀（用户实报"候选窗口一闪而过"）。前台仍
	// 在本进程内（窗口间切换）交给 TSF 的 onKillThreadFocus 兜底；UWP 内容
	// 进程则以本线程仍持有键盘焦点（GetFocus）为准——用户切走应用时焦点
	// 必然离开本线程，那时再隐藏。
	DWORD foregroundPid = 0;
	::GetWindowThreadProcessId(foreground, &foregroundPid);
	if (foregroundPid == ::GetCurrentProcessId()) {
		return;
	}
	if (::GetFocus() != nullptr) {
		return;
	}
	std::wostringstream log;
	log << L"[TextService::focusWatchdog] hide candidates early fg_hwnd=0x"
		<< std::hex << reinterpret_cast<UINT_PTR>(foreground) << std::dec
		<< L" fg_tid=" << foregroundThread;
	appendCandidateWindowLog(log.str());
	hideCandidates();
}

// static
void CALLBACK TextService::onCandidateFocusWatchdog(HWND hwnd, UINT msg, UINT_PTR id, DWORD time) {
	// 本定时器只挂在候选窗上（ImeWindow 派生，Window 基类在偏移 0），
	// 与 onMessageTimeout 同一写法；项目关闭 RTTI（/GR-），不能用 dynamic_cast。
	Ime::ImeWindow* imeWindow = static_cast<Ime::ImeWindow*>(Ime::Window::fromHwnd(hwnd));
	if (!imeWindow) {
		return;
	}
	TextService* self = static_cast<TextService*>(imeWindow->textService());
	if (self) {
		self->checkCandidateFocus();
	}
}

// 首次显示兜底。80ms 的取值依据：本次 28 轮里最晚的 top 变化是 +47ms
//（#8/#16），50ms 只有 3ms 余量；SetTimer 默认 15.6ms 粒度，取 80ms 留
// ~33ms 余量，宁可让同位置轮次晚 ~80ms 出现，也不要在换行轮次提前闪旧行。
static const UINT_PTR kCandidateShowFallbackTimerId = 3;
static const UINT kCandidateShowFallbackMs = 80;

void TextService::startCandidateShowFallbackTimer() {
	if (!candidateWindow_ || !candidateWindow_->hwnd() ||
		candidateShowFallbackTimerId_ || !pendingCandidateShow_) {
		return;
	}
	candidateShowFallbackTimerId_ = ::SetTimer(
		candidateWindow_->hwnd(),
		kCandidateShowFallbackTimerId,
		kCandidateShowFallbackMs,
		(TIMERPROC)TextService::onCandidateShowFallbackTimer);
	if (!candidateShowFallbackTimerId_) {
		// 定时器没建起来就没有别的解除挂起路径：按兜底语义原位立即显示。
		appendCandidateWindowLog(
			L"[TextService::startCandidateShowFallbackTimer] SetTimer failed; showing in place");
		maybeShowPendingCandidateWindow();
	}
}

void TextService::stopCandidateShowFallbackTimer() {
	if (candidateShowFallbackTimerId_ && candidateWindow_) {
		::KillTimer(candidateWindow_->hwnd(), candidateShowFallbackTimerId_);
	}
	candidateShowFallbackTimerId_ = 0;
}

void TextService::onCandidateShowFallback() {
	stopCandidateShowFallbackTimer();
	if (!pendingCandidateShow_ || !isComposing()) {
		return;
	}
	// 兜底只负责"最晚显示"，绝不参与冻结。
	// 这里不发会走 inputRect 的查询（70ms capture 会被兜底的 out-of-key
	// 查询顺带触发），只用 move 阶段缓存的 provisional rect 直接移动；
	// updateAnchor=false 保证不写 lastCommittedAnchor_。
	// 一次 provisional 都没取到时保持原位置显示，避免整轮看不见。
	if (hasLastProvisionalRect_) {
		applyCandidateWindowPosition(
			lastProvisionalRect_, L"showFallback", false, false);
	}
	maybeShowPendingCandidateWindow();
}

// static
void CALLBACK TextService::onCandidateShowFallbackTimer(
	HWND hwnd, UINT msg, UINT_PTR id, DWORD time) {
	Ime::ImeWindow* imeWindow =
		static_cast<Ime::ImeWindow*>(Ime::Window::fromHwnd(hwnd));
	if (!imeWindow) {
		return;
	}
	TextService* self = static_cast<TextService*>(imeWindow->textService());
	if (self) {
		self->onCandidateShowFallback();
	}
}

void TextService::clearPendingCandidateShow() {
	stopCandidateShowFallbackTimer();
	pendingCandidateShow_ = false;
}

void TextService::showCandidateWindowNow() {
	clearPendingCandidateShow();
	if (candidateWindow_) {
		candidateWindow_->Show(shouldShowCandidateWindowUI_ ? TRUE : FALSE);
	}
}

void TextService::maybeShowPendingCandidateWindow() {
	if (!pendingCandidateShow_) {
		return;
	}
	showCandidateWindowNow();
}

// message window
void TextService::showMessage(Ime::EditSession* session, std::wstring message, int duration) {
	if (effectiveUiLess()) {
		hideMessage();
		return;
	}

	// remove previous message if there's any
	hideMessage();
	// FIXME: reuse the window whenever possible
	messageWindow_ = make_unique<Ime::MessageWindow>(this, session);
	messageWindow_->setFont(font_);
	messageWindow_->setText(message);
	
	int x = 0, y = 0;
	if(isComposing()) {
		RECT rc;
		if(inputRect(session, &rc)) {
			x = rc.left;
			y = rc.bottom;
		}
	}
	messageWindow_->move(x, y);
	messageWindow_->show();

	messageTimerId_ = ::SetTimer(messageWindow_->hwnd(), 1, duration * 1000, (TIMERPROC)TextService::onMessageTimeout);
}

void TextService::updateMessageWindow(Ime::EditSession* session) {
    if (messageWindow_) {
        RECT textRect;
        // get the position of composition area from TSF
        if (inputRect(session, &textRect)) {
            // FIXME: where should we put the message window?
            messageWindow_->move(textRect.left, textRect.bottom);
        }
    }
}

void TextService::hideMessage() {
	if(messageTimerId_) {
		::KillTimer(messageWindow_->hwnd(), messageTimerId_);
		messageTimerId_ = 0;
	}
	if(messageWindow_) {
		messageWindow_ = nullptr;
	}
}

// called when the message window timeout
void TextService::onMessageTimeout() {
	hideMessage();
}

// static
void CALLBACK TextService::onMessageTimeout(HWND hwnd, UINT msg, UINT_PTR id, DWORD time) {
	Ime::MessageWindow* messageWindow = (Ime::MessageWindow*)Ime::Window::fromHwnd(hwnd);
	assert(messageWindow);
	if(messageWindow) {
		TextService* pThis = (Moqi::TextService*)messageWindow->textService();
		pThis->onMessageTimeout();
	}
}


void TextService::updateLangButtons() {
}

// 便笺图标消失的根治（2026-11-06 实证）：输入指示器在某些焦点线程上不会
// 主动（重新）拉取语言栏项——按钮注册成功、GetIcon 也拿到图标，但指示器
// 不来问 GetInfo，任务栏上"中"就不显示。最先在 AppContainer 进程（便笺等
// UWP）实证；同日进一步实证普通 Win32 进程（wezterm/TotalCommander/记事本）
// 同样会停在"不再拉取"的状态——焦点路过无 TSF 的前台窗口（如 daemon 的
// 部署结果弹窗）后复现，手动切换一次输入法能让图标回来，说明强制刷新
// 路径有效。因此推送不按进程类型门控：对每个已注册按钮发一次 OnUpdate
// 事件，指示器收到后重新拉取。调用点都是低频事件（激活/焦点切换/按钮
// 增删），无每键代价。
void TextService::pushLangBarUpdateForIndicator(const wchar_t* reason) {
	if (langBarButtonsById_.empty()) {
		return;
	}
	for (auto& entry : langBarButtonsById_) {
		if (entry.second) {
			entry.second->update(TF_LBI_ICON | TF_LBI_STATUS);
		}
	}
	appendRpcTraceLog(L"[langbar] push update tid=" +
	                  std::to_wstring(::GetCurrentThreadId()) +
	                  L" exe=" + processBaseName(currentProcessPath()) +
	                  L" reason=" + (reason ? reason : L"?") +
	                  L" buttons=" + std::to_wstring(langBarButtonCount()));
}

// bug#21 根因（2026-11-05）：语言栏按钮原先按 Client 各建一套。同一进程里
// 会有多个 Client 先后出现（onActivate 的 RPC 回执建一套、ensureClientForProfile
// 又建一套；切焦点时 Client 反复创建/销毁），于是同一 id 的按钮被建了多次、
// AddItem 了多次。windows-mode-icon 用的是**固定系统 GUID** {2C77A81E}，
// msctf 的语言栏里同一 GUID 只能有一项——后注册的把先注册的顶掉，两边的 map
// 却都以为自己那套还在。表现就是"中英图标莫名其妙没了/只剩一个"，且每次
// 切焦点（新建 Client）都可能换一遍，重启也躲不过。
// 现在按钮注册表归 TextService 独占：同 id 只建一次、只 AddItem 一次，
// 后续 Client 拿到的是同一个对象、只做状态更新。
Moqi::LangBarButton* TextService::langBarButtonForId(const std::string& id) {
	auto it = langBarButtonsById_.find(id);
	return it == langBarButtonsById_.end() ? nullptr : it->second;
}

void TextService::registerLangBarButton(const std::string& id,
                                        Ime::ComPtr<Moqi::LangBarButton> button) {
	langBarButtonsById_[id] = std::move(button);
}

// bug#21 现场取证（2026-11-05）：语言栏图标"莫名其妙不显示"在不同机器上表现
// 不一（本机正常、另一台必现）。真实病因有三种可能，必须能靠日志区分：
//   ① 图标没加载成功 → [icon] load failed / GetIcon with no icon
//   ② 按钮没在 msctf 语言栏注册表里 → 本函数显示的注册数量与 AddItem 结果
//   ③ 按钮在注册表里但 msctf 不再来问 → 切焦点后 GetInfo/GetStatus 不再出现
// 本函数在每次焦点切换时把"我们以为注册了哪些按钮"打出来，配合 GetInfo/
// GetStatus 的变化日志即可把三者分开。trace 档（常规焦点切换频率高，
// error 档不落——用户 2026-11-05 反馈日志不受控）。
void TextService::dumpLangBarState(const wchar_t* reason) {
	std::wostringstream log;
	log << L"[langbar] " << (reason ? reason : L"?")
	    << L" buttons=" << langBarButtonCount()
	    << L" client=" << boolText(client_ != nullptr)
	    << L" activated=" << boolText(isActivated())
	    << L" keyboard_open=" << boolText(isKeyboardOpened())
	    << L" exe=" << processBaseName(currentProcessPath());
	appendRpcTraceLog(log.str());
}

// 取显示器级实时 DPI（设置改完即生效），不依赖窗口消息：隐藏的候选窗收
// 不到 WM_DPICHANGED，GetDpiForWindow 也会一直挂在旧值（实测系统缩放
// 125%→100% 后候选窗字号挂 125% 数小时不回退，直到某次窗口事件刷新了
// DPI 关联才恢复）。取不到（老系统/窗口为空/调用失败）返回 0，调用方
// 退回主屏 DC 口径（与旧行为一致）。多屏 DPI 不同时同样正确：check 在
// 候选窗移动后跑，这里给的就是所在显示器的实时值。
static UINT candidateWindowDpi(HWND hwnd) {
	if (hwnd == nullptr) {
		return 0;
	}
	// MDT_EFFECTIVE_DPI = 0（shcore.h 的 MONITOR_DPI_TYPE 首值），不引头文件
	using GetDpiForMonitorFunc = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
	static GetDpiForMonitorFunc getDpiForMonitor = []() -> GetDpiForMonitorFunc {
		HMODULE shcore = ::LoadLibraryW(L"shcore.dll");
		return shcore != nullptr
			? reinterpret_cast<GetDpiForMonitorFunc>(
				reinterpret_cast<void*>(::GetProcAddress(shcore, "GetDpiForMonitor")))
			: nullptr;
	}();
	if (getDpiForMonitor != nullptr) {
		const HMONITOR monitor = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
		UINT dpiX = 0;
		UINT dpiY = 0;
		if (monitor != nullptr &&
			SUCCEEDED(getDpiForMonitor(monitor, 0, &dpiX, &dpiY)) && dpiY != 0) {
			return dpiY;
		}
	}
	using GetDpiForWindowFunc = UINT(WINAPI*)(HWND);
	static GetDpiForWindowFunc getDpiForWindow = []() -> GetDpiForWindowFunc {
		HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
		return user32 != nullptr
			? reinterpret_cast<GetDpiForWindowFunc>(
				reinterpret_cast<void*>(::GetProcAddress(user32, "GetDpiForWindow")))
			: nullptr;
	}();
	if (getDpiForWindow != nullptr) {
		return getDpiForWindow(hwnd);
	}
	return 0;
}

int TextService::candFontHeight(HWND forWindow) {
	const UINT dpi = candidateWindowDpi(forWindow);
	if (dpi != 0) {
		return -MulDiv(candFontSize_, dpi, 72);
	}
	int candFontHeight_ = -candFontSize_;
	HDC hdc = GetDC(NULL);
	if (hdc)
	{
		candFontHeight_ = -MulDiv(candFontSize_, GetDeviceCaps(hdc, LOGPIXELSY), 72);
		ReleaseDC(NULL, hdc);
	}
	return candFontHeight_;
}

int TextService::candCommentFontHeight(HWND forWindow) {
	const UINT dpi = candidateWindowDpi(forWindow);
	if (dpi != 0) {
		return -MulDiv(candCommentFontSize_, dpi, 72);
	}
	int candFontHeight_ = -candCommentFontSize_;
	HDC hdc = GetDC(NULL);
	if (hdc)
	{
		candFontHeight_ = -MulDiv(candCommentFontSize_, GetDeviceCaps(hdc, LOGPIXELSY), 72);
		ReleaseDC(NULL, hdc);
	}
	return candFontHeight_;
}

void TextService::applyCandidateAppearanceNow() {
	if (!updateFont_) {
		return;
	}

	HFONT baseFont = font_;
	if (!baseFont) {
		baseFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
	}

	LOGFONT lf{};
	GetObject(baseFont, sizeof(lf), &lf);
	if (font_) {
		::DeleteObject(font_);
		font_ = nullptr;
	}
	if (commentFont_) {
		::DeleteObject(commentFont_);
		commentFont_ = nullptr;
	}

	lf.lfHeight = candFontHeight(candidateWindow_ ? candidateWindow_->hwnd() : nullptr);
	lf.lfWeight = FW_NORMAL;
	const std::wstring& candFontName =
	    candFontName_.empty() ? std::wstring(kDefaultCandFontFace) : candFontName_;
	wcsncpy_s(lf.lfFaceName, _countof(lf.lfFaceName), candFontName.c_str(), _TRUNCATE);
	font_ = CreateFontIndirect(&lf);

	lf.lfHeight = candCommentFontHeight(candidateWindow_ ? candidateWindow_->hwnd() : nullptr);
	const std::wstring& commentFontName =
		candCommentFontName_.empty() ? std::wstring(kDefaultCommentFontFace) : candCommentFontName_;
	wcsncpy_s(lf.lfFaceName, _countof(lf.lfFaceName), commentFontName.c_str(), _TRUNCATE);
	commentFont_ = CreateFontIndirect(&lf);
	updateFont_ = false;

	if (messageWindow_) {
		messageWindow_->setFont(font_);
	}
	if (candidateWindow_) {
		candidateWindow_->setFont(font_);
		candidateWindow_->setCommentFont(commentFont_);
	}
	refreshCandidateAppearance();
}

// 候选窗跨屏（多显示器 DPI 不同）/ 系统缩放改变时按所在显示器实时 DPI
// 重建字体并重算窗口尺寸。WM_DPICHANGED（窗口可见时）、每次显示/移动后
// 都会到这里；DPI 源是显示器级实时值，隐藏窗口的陈旧 DPI 不影响。
void TextService::checkCandidateWindowDpiChanged() {
	if (!candidateWindow_) {
		return;
	}
	const UINT dpi = candidateWindowDpi(candidateWindow_->hwnd());
	if (dpi == 0 || dpi == appliedCandidateDpi_) {
		return;
	}
	appliedCandidateDpi_ = dpi;
	updateFont_ = true;
	applyCandidateAppearanceNow();
	std::wostringstream log;
	log << L"[TextService::checkCandidateWindowDpiChanged] dpi=" << dpi;
	appendCandidateWindowLog(log.str());
}

void TextService::onCandidateWindowDpiChanged() {
	appliedCandidateDpi_ = 0;
	checkCandidateWindowDpiChanged();
}

void TextService::setCandPerRow(int candPerRow) {
	candPerRow_ = candPerRow;
	// 见头文件注释：列数改变必须立刻重排已存在的候选窗，不能等下一次
	// contentChanged（菜单改数时组字内容通常没变，那个分支会被跳过）。
	refreshCandidateAppearance();
}

void TextService::setCandSpacing(int candSpacing) {
	candSpacing_ = candSpacing;
	refreshCandidateAppearance();
}

void TextService::refreshCandidateAppearance() {
	if (!candidateWindow_) {
		return;
	}
	candidateWindow_->setUseCursor(candUseCursor_);
	candidateWindow_->setCandPerRow(candPerRow_);
	candidateWindow_->setCandSpacing(candSpacing_);
	candidateWindow_->setBackgroundColor(candBackgroundColor_);
	candidateWindow_->setHighlightColor(candHighlightColor_);
	candidateWindow_->setTextColor(candTextColor_);
	candidateWindow_->setHighlightTextColor(candHighlightTextColor_);
	candidateWindow_->setPreeditText(effectiveInlinePreedit() ? L"" : candidatePreedit_);
	candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
	candidateWindow_->recalculateSize();
	candidateWindow_->refresh();
	refreshCandidates();
}

void TextService::applyUiLessOverrideState() {
	shouldShowCandidateWindowUI_ = !effectiveUiLess();
	if (!tsfCandidateUiEnabled()) {
		destroyCandidateWindow();
		hideMessage();
		return;
	}
	if (candidateWindow_) {
		candidateWindow_->setPreeditText(effectiveInlinePreedit() ? L"" : candidatePreedit_);
		candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
		showCandidateWindowNow();
	}
	if (effectiveUiLess()) {
		hideMessage();
	}
	refreshCandidates();
}

bool TextService::ensureClientForCurrentProfile(const wchar_t* reason) {
	if (client_) {
		return true;
	}
	if (::IsEqualGUID(currentLangProfile_, GUID_NULL)) {
		logDebug(std::wstring(L"[ensureClient] no current profile reason=") + (reason ? reason : L"<null>"));
		return false;
	}
	try {
		logDebug(std::wstring(L"[ensureClient] creating lazy client reason=") + (reason ? reason : L"<null>") +
			L" profile=" + guidToString(currentLangProfile_));
		client_ = std::make_unique<Client>(this, currentLangProfile_);
		client_->onActivate();
		return client_ != nullptr;
	}
	catch (...) {
		logDebug(std::wstring(L"[ensureClient] caught exception reason=") + (reason ? reason : L"<null>"));
		closeClient();
		return false;
	}
}

void TextService::closeClient() {
	// deactive currently active language profile
	if (client_) {
		// disconnect from the server
		client_->onDeactivate();
		client_ = nullptr;
		// detroy UI resources
		hideMessage();
		destroyCandidateWindow();
	}
}

} // namespace Moqi
