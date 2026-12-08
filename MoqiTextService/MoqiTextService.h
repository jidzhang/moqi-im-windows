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

#ifndef NODE_TEXT_SERVICE_H
#define NODE_TEXT_SERVICE_H

#include <LibIME2/src/TextService.h>
#include <LibIME2/src/MessageWindow.h>
#include <LibIME2/src/EditSession.h>
#include <LibIME2/src/LangBarButton.h>
#include "MoqiImeModule.h"
#include "MoqiCandidateWindow.h"
#include <sys/types.h>
#include "MoqiClient.h"
#include <algorithm>
#include <memory>


namespace Moqi {

class TextService: public Ime::TextService {
	friend class Client;
public:
	TextService(ImeModule* module);

	// 候选窗消息泵需要触发异步轮询（WM_TIMER → pollAsyncForUi）。
	Client* client() const { return client_.get(); }

	// 语言栏按钮注册表（进程级，bug#21 根因修复）：按钮 id → 按钮对象。
	// 旧实现把这张表放在 Client 里，而同一进程里会先后/同时存在多个 Client
	//（onActivate 的 RPC 回执建一套、ensureClientForCurrentProfile 又建一套；
	// 切焦点时 Client 反复创建销毁）。两套按钮里 windows-mode-icon 用的是
	// 固定系统 GUID {2C77A81E}，msctf 里同 GUID 只能有一项——后注册的把先注册
	// 的顶掉，而两边的 map 都以为自己那套还在，于是语言栏上"只剩一个/没有"。
	// 现在按钮归 TextService 独占：同 id 只建一次、只 AddItem 一次，Client 只更新。
	Moqi::LangBarButton* langBarButtonForId(const std::string& id);
	void registerLangBarButton(const std::string& id,
	                           Ime::ComPtr<Moqi::LangBarButton> button);
	size_t langBarButtonCount() const { return langBarButtonsById_.size(); }
	// AppContainer 进程（便笺等 UWP）专用：输入指示器对这类焦点线程不会
	// 主动拉取语言栏项，按钮注册成功也不显示。对每个已注册按钮发一次
	// OnUpdate，等价于手动切换输入法的强制刷新。普通 Win32 进程直接返回。
	void pushLangBarUpdateForIndicator(const wchar_t* reason);

	virtual void onActivate();
	virtual void onDeactivate();

	virtual void onFocus();
	virtual void onSetFocus() override;
	virtual void onKillFocus() override;
	virtual void onSetThreadFocus() override;
	virtual void onKillThreadFocus() override;

	virtual bool filterKeyDown(Ime::KeyEvent& keyEvent);
	virtual bool onKeyDown(Ime::KeyEvent& keyEvent, Ime::EditSession* session);

	virtual bool filterKeyUp(Ime::KeyEvent& keyEvent);
	virtual bool onKeyUp(Ime::KeyEvent& keyEvent, Ime::EditSession* session);

	virtual bool onPreservedKey(const GUID& guid);
	STDMETHODIMP OnPreservedKey(ITfContext* pContext, REFGUID rguid, BOOL* pfEaten) override;

	virtual bool onCommand(UINT id, CommandType type);

	// called when a language bar button needs a menu
	virtual bool onMenu(LangBarButton* btn, ITfMenu* pMenu);

	// called when a language bar button needs a menu
	virtual HMENU onMenu(LangBarButton* btn);

	// called when a compartment value is changed
	virtual void onCompartmentChanged(const GUID& key);

	// called when the keyboard is opened or closed
	virtual void onKeyboardStatusChanged(bool opened);

	// called just before current composition is terminated for doing cleanup.
	// if forced is true, the composition is terminated by others, such as
	// the input focus is grabbed by another application.
	// if forced is false, the composition is terminated gracefully by endComposition().
	virtual void onCompositionStarted() override;
	virtual void onCompositionTerminated(bool forced);

	virtual void onLangProfileActivated(REFIID lang);

	virtual void onLangProfileDeactivated(REFIID lang);

	virtual void onLayoutChange(ITfContext* context, TfLayoutCode code, ITfContextView* view) override;

	// methods called by Moqi::Client
	int candPerRow() const {
		return candPerRow_;
	}

	// 列数/间距改变必须立即重排已存在的候选窗：这两项只在
	// updateCandidates() 的 contentChanged 分支里被同步，而菜单改数时组字
	// 内容往往没变（isCandidateContentApplied 判真），整块被跳过，结果
	// "总候选 5、每行还是 3"（2026-11-19 Win7 x86 用户实报；Win10 上被
	// daemon refreshPageSize 重建 schema 间接掩盖）。实现见 .cpp。
	void setCandPerRow(int candPerRow);

	int candSpacing() const {
		return candSpacing_;
	}

	void setCandSpacing(int candSpacing);

	std::wstring selKeys() const {
		return selKeys_;
	}

	void setSelKeys(std::wstring selKeys) {
		selKeys_ = selKeys;
	}

	bool candUseCursor() const {
		return candUseCursor_;
	}

	void setCandUseCursor(bool candUseCursor) {
		candUseCursor_ = candUseCursor;
	}

	std::wstring candFontName() const {
		return candFontName_;
	}

	void setCandFontName(std::wstring candFontName) {
		candFontName_ = candFontName;
		updateFont_ = true;
		applyCandidateAppearanceNow();
	}

	std::wstring candCommentFontName() const {
		return candCommentFontName_;
	}

	void setCandCommentFontName(std::wstring candCommentFontName) {
		candCommentFontName_ = candCommentFontName;
		updateFont_ = true;
		applyCandidateAppearanceNow();
	}

	int candFontSize() {
		return candFontSize_;
	}

	void setCandFontSize(int candFontSize) {
		candFontSize_ = candFontSize;
		updateFont_ = true;
		applyCandidateAppearanceNow();
	}

	int candCommentFontSize() const {
		return candCommentFontSize_;
	}

	void setCandCommentFontSize(int candCommentFontSize) {
		candCommentFontSize_ = candCommentFontSize;
		updateFont_ = true;
		applyCandidateAppearanceNow();
	}

	// 候选窗所在显示器 DPI 变化（跨屏/WM_DPICHANGED）时重建字体并重排。
	void checkCandidateWindowDpiChanged();
	void onCandidateWindowDpiChanged();

	COLORREF candBackgroundColor() const {
		return candBackgroundColor_;
	}

	void setCandBackgroundColor(COLORREF color) {
		candBackgroundColor_ = color;
	}

	COLORREF candHighlightColor() const {
		return candHighlightColor_;
	}

	void setCandHighlightColor(COLORREF color) {
		candHighlightColor_ = color;
	}

	COLORREF candTextColor() const {
		return candTextColor_;
	}

	void setCandTextColor(COLORREF color) {
		candTextColor_ = color;
	}

	COLORREF candHighlightTextColor() const {
		return candHighlightTextColor_;
	}

	void setCandHighlightTextColor(COLORREF color) {
		candHighlightTextColor_ = color;
	}

	COLORREF candCommentColor() const {
		return candCommentColor_;
	}

	void setCandCommentColor(COLORREF color) {
		candCommentColor_ = color;
	}

	COLORREF candCommentHighlightColor() const {
		return candCommentHighlightColor_;
	}

	void setCandCommentHighlightColor(COLORREF color) {
		candCommentHighlightColor_ = color;
	}

	bool inlinePreedit() const {
		return inlinePreedit_;
	}

	bool effectiveUiLess() const {
		return isUiLess() || autoUiLessOverride_ || manualUiLessOverride_;
	}

	bool effectiveInlinePreedit() const {
		if (autoInlinePreeditDisabled_) {
			return false;
		}
		return effectiveUiLess() || inlinePreedit_;
	}

	bool effectiveExternalPreedit() const {
		return !effectiveInlinePreedit();
	}

	bool tsfCandidateUiEnabled() const {
		return !autoDisableTsfCandidateUi_;
	}

	virtual bool inlinePreeditEnabledForComposition() const override {
		return effectiveInlinePreedit();
	}

	virtual bool shouldUseDummyCompositionAnchor() const override {
		return !effectiveUiLess() && autoDummyAnchorCompat_;
	}

	void setInlinePreedit(bool inlinePreedit) {
		inlinePreedit_ = inlinePreedit;
		if (candidateWindow_) {
			candidateWindow_->setPreeditText(effectiveInlinePreedit() ? L"" : candidatePreedit_);
			candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
			invalidateCandidateUiCache();
		}
	}

	bool autoPairQuotes() const {
		return autoPairQuotes_;
	}

	void setAutoPairQuotes(bool autoPairQuotes) {
		autoPairQuotes_ = autoPairQuotes;
	}

	void suppressNextCompositionTerminatedNotification() {
		suppressNextCompositionTerminatedNotification_ = true;
	}

	const std::wstring& candidatePreedit() const {
		return candidatePreedit_;
	}

	void setCandidatePreedit(std::wstring preedit) {
		if (candidatePreedit_ == preedit) {
			return;
		}
		candidatePreedit_ = preedit;
		if (candidatePreeditCursor_ > static_cast<int>(candidatePreedit_.length())) {
			candidatePreeditCursor_ = static_cast<int>(candidatePreedit_.length());
		}
		if (candidateWindow_) {
			candidateWindow_->setPreeditText(effectiveInlinePreedit() ? L"" : candidatePreedit_);
			candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
		}
	}

	void setCandidatePreeditCursor(int cursor) {
		cursor = (std::max)(0, (std::min)(cursor, static_cast<int>(candidatePreedit_.length())));
		if (candidatePreeditCursor_ == cursor) {
			return;
		}
		candidatePreeditCursor_ = cursor;
		if (candidateWindow_) {
			candidateWindow_->setPreeditCursor(effectiveInlinePreedit() ? 0 : candidatePreeditCursor_);
		}
	}

	bool showingCandidates() {
		return showingCandidates_;
	}

	bool pendingCandidateRecovery() const {
		return pendingCandidateRecovery_;
	}

	// candidate window
	void showCandidates(Ime::EditSession* session);
	void updateCandidates(Ime::EditSession* session);
    void updateCandidatesWindow(Ime::EditSession* session);
	void hideCandidates(bool preserveRecoveryState = false);
	bool highlightCandidate(int index);
	bool selectCandidate(int index);
	bool changeCandidatePage(bool backward);

	void refreshCandidates();
	bool setCandidateCursor(int cursor);
	bool hasCandidateWindow() const {
		return candidateWindow_ != nullptr;
	}

	// message window
	void showMessage(Ime::EditSession* session, std::wstring message, int duration = 3);
    void updateMessageWindow(Ime::EditSession* session);
	void hideMessage();

private:
	virtual ~TextService(void);  // COM object should only be deleted using Release()

	void onMessageTimeout();
	static void CALLBACK onMessageTimeout(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);

	// 前台看门狗：候选窗显示期间轮询前台窗口，不等 TSF 的焦点通知（实测晚 ~100ms）
	void startCandidateFocusWatchdog();
	void stopCandidateFocusWatchdog();
	void checkCandidateFocus();
	static void CALLBACK onCandidateFocusWatchdog(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);

	// 首次显示兜底：隐藏窗口在本轮拿到可信位置（换行/capture）之前不 Show；
	// 若兜底到期仍没有，用当时最新 provisional rect 先 move 再 Show。
	void startCandidateShowFallbackTimer();
	void stopCandidateShowFallbackTimer();
	void onCandidateShowFallback();
	static void CALLBACK onCandidateShowFallbackTimer(HWND hwnd, UINT msg, UINT_PTR id, DWORD time);
	void maybeShowPendingCandidateWindow();
	// 取消挂起的首次显示（停兜底定时器、清挂起标志）。
	void clearPendingCandidateShow();
	// 立即显示候选窗（UI-less 宿主不显示），并取消挂起。所有 Show 的唯一入口。
	void showCandidateWindowNow();
	// 纯定位/移动（CUAS 避让/夹取/DPI/日志）。updateAnchor=false 时只移动
	// 窗口，不更新"上一轮已 capture 锚点"；兜底路径用它，绝不冻结。
	bool applyCandidateWindowPosition(const RECT& textRect, const wchar_t* reason,
	                                  bool throttleSamePosition, bool updateAnchor);

	void updateLangButtons(); // update status of language bar buttons
	// bug#21 现场取证：把"我们注册了哪些按钮 + msctf 侧栏项总数"打到
	// tsf-key-guard.log，用于区分图标没加载 / 栏项没注册 / msctf 不来问。
	void dumpLangBarState(const wchar_t* reason);

	void createCandidateWindow(Ime::EditSession* session);
	void destroyCandidateWindow();
	bool ensureCandidateWindowValid(const wchar_t* reason);
	int candFontHeight(HWND forWindow = nullptr);
	int candCommentFontHeight(HWND forWindow = nullptr);
	void applyCandidateAppearanceNow();
	void refreshCandidateAppearance();
	void applyUiLessOverrideState();
	void invalidateCandidateUiCache();
	bool isCandidateContentApplied(const std::wstring& renderedPreedit) const;
	void markCandidateContentApplied(const std::wstring& renderedPreedit);
	bool moveCandidateWindowToInputRect(Ime::EditSession* session, const wchar_t* reason, bool throttleSamePosition);

	bool ensureClientForCurrentProfile(const wchar_t* reason);
	void closeClient();

private:
	bool validCandidateListElementId_;
	DWORD candidateListElementId_;
	bool shouldShowCandidateWindowUI_;
	bool manualUiLessOverride_;
	bool autoUiLessOverride_;
	bool autoDummyAnchorCompat_;
	bool autoInlinePreeditDisabled_;
	bool autoDisableTsfCandidateUi_;
	Ime::ComPtr<Moqi::CandidateWindow> candidateWindow_; // this is a ref-counted COM object and should not be managed with std::unique_ptr
	bool showingCandidates_;
	bool pendingCandidateRecovery_;
	std::vector<CandidateUiItem> candidates_; // current candidate list
	std::vector<CandidateUiItem> appliedCandidates_;
	std::wstring appliedSelKeys_;
	std::wstring appliedCandidatePreedit_;
	bool hasAppliedCandidateContent_;
	bool hasAppliedCandidateCursor_;
	int appliedCandidateCursor_;
	bool hasLastCandidateWindowPos_;
	POINT lastCandidateWindowPos_;
	ULONGLONG lastCandidateWindowMoveTick_;
	// 上一轮已 capture 的组字锚点（跨组字保留）。用于判断 wait 阶段的
	// provisional rect 是否还是上一轮的位置；不参与 70ms/第二键冻结判定。
	bool hasLastCommittedAnchor_;
	// 当前候选窗 HWND 是否已经被 move 摆放。重建窗口后置 false，确保
	// 首次显示不会停在 0,0 或更旧的坐标。
	bool candidateWindowPlaced_;
	// 本轮第一个 provisional rect 的 top（上一轮锚点所在行）。换行判断的
	// 唯一基准；onCompositionStarted 重置。
	bool hasFirstProvisionalTop_;
	int firstProvisionalTop_;
	// 隐藏窗口等待可信位置时，首次 Show 被挂起。
	bool pendingCandidateShow_;
	// 最新 provisional rect 缓存：兜底直接 move+Show，不再发会 capture 的
	// inputRect 查询。组字边界清理。
	bool hasLastProvisionalRect_;
	RECT lastProvisionalRect_;
	UINT_PTR candidateShowFallbackTimerId_;
	// 本轮组字开始时焦点窗口是否有 HIMC（IMM/CUAS 兼容层宿主）。有才启用
	// 换行判定 + 推迟显示 + 兜底；原生 TSF 宿主立即 Show、照常 move。
	// 开始一次、缓存整轮，结束/取消清理。
	bool imeHostUsesImm_;
	std::unique_ptr<Ime::MessageWindow> messageWindow_;
	UINT messageTimerId_;
	UINT_PTR candidateFocusWatchdogTimerId_;
	HFONT font_;
	HFONT commentFont_;
	bool updateFont_;
	UINT appliedCandidateDpi_;
	int candPerRow_;
	int candSpacing_;
	std::wstring selKeys_;
	bool candUseCursor_;
	std::wstring candFontName_;
	std::wstring candCommentFontName_;
	int candFontSize_;
	int candCommentFontSize_;
	COLORREF candBackgroundColor_;
	COLORREF candHighlightColor_;
	COLORREF candTextColor_;
	COLORREF candHighlightTextColor_;
	COLORREF candCommentColor_;
	COLORREF candCommentHighlightColor_;
	bool inlinePreedit_;
	bool autoPairQuotes_;
	bool suppressNextCompositionTerminatedNotification_;
	std::wstring candidatePreedit_;
	int candidatePreeditCursor_;

	HMENU popupMenu_;

	std::unique_ptr<Client> client_; // connection client
	GUID currentLangProfile_;

	// 语言栏按钮归 TextService 独占（bug#21）：见 langBarButtonForId 注释。
	// 用 unordered_map<string, ComPtr> 保序无所谓，关键是"同 id 唯一"。
	std::unordered_map<std::string, Ime::ComPtr<Moqi::LangBarButton>>
	    langBarButtonsById_;
};

}

#endif
