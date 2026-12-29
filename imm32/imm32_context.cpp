#include "imm32_context.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "../dll/input_session.h"
#include "../shared/runtime_paths.h"
#include "../shared/utf_utils.h"
#include "imm32_ime.h"
#include "imm32_trace.h"
#include "legacy_editor_compat.h"

namespace pinyin_imm32 {
namespace {

constexpr UINT kMaxTransMessageCapacity = 64;

bool KeyDown(const BYTE* keyState, int vk) {
    return keyState != nullptr && vk >= 0 && vk < 256 &&
           (keyState[vk] & 0x80) != 0;
}

bool ShiftDown(const BYTE* keyState) {
    return KeyDown(keyState, VK_SHIFT) || KeyDown(keyState, VK_LSHIFT) ||
           KeyDown(keyState, VK_RSHIFT);
}

bool CtrlDown(const BYTE* keyState) {
    return KeyDown(keyState, VK_CONTROL) || KeyDown(keyState, VK_LCONTROL) ||
           KeyDown(keyState, VK_RCONTROL);
}

bool AltDown(const BYTE* keyState) {
    return KeyDown(keyState, VK_MENU) || KeyDown(keyState, VK_LMENU) ||
           KeyDown(keyState, VK_RMENU);
}

bool WinDown(const BYTE* keyState) {
    return KeyDown(keyState, VK_LWIN) || KeyDown(keyState, VK_RWIN);
}

bool CapsLockOn(const BYTE* keyState) {
    if (keyState != nullptr && (keyState[VK_CAPITAL] & 1) != 0) return true;
    return (GetKeyState(VK_CAPITAL) & 1) != 0;
}

bool IsKeyUpEvent(LPARAM lKeyData) {
    return (static_cast<ULONG_PTR>(lKeyData) & (1ULL << 31)) != 0;
}

void AppendMessage(std::vector<TRANSMSG>& messages, UINT message,
                   WPARAM wParam, LPARAM lParam) {
    messages.push_back(TRANSMSG{message, wParam, lParam});
}

UINT CopyMessagesToTransBuffer(LPTRANSMSGLIST buffer,
                               const std::vector<TRANSMSG>& messages) {
    if (!buffer) return 0;
    // IMM32 callers initialize uMsgCount with the number of TRANSMSG slots
    // they allocated. The structure itself contains at least one slot even
    // when a minimal host passes zero.
    UINT capacity = buffer->uMsgCount;
    if (capacity == 0) capacity = 1;
    capacity = std::min(capacity, kMaxTransMessageCapacity);
    const UINT count = static_cast<UINT>(
        std::min<std::size_t>(messages.size(), capacity));
    for (UINT i = 0; i < count; ++i) {
        buffer->TransMsg[i] = messages[i];
    }
    buffer->uMsgCount = count;
    if (messages.size() > count) {
        Imm32Trace("IMM32 message buffer truncated: produced=%zu capacity=%u",
                   messages.size(), capacity);
    }
    return count;
}

bool IsNextPageKey(UINT vKey, bool shift, const PinyinSettings& settings) {
    switch (vKey) {
    case VK_NEXT:
        return settings.enablePageUpDown;
    case VK_TAB:
        return settings.enableTabPage && !shift;
    case VK_OEM_PLUS:
        return settings.enableMinusEqualsPage;
    case VK_OEM_PERIOD:
        return settings.enableCommaPeriodPage;
    case VK_OEM_6:
        return settings.enableBracketPage;
    default:
        return false;
    }
}

bool IsPreviousPageKey(UINT vKey, bool shift, const PinyinSettings& settings) {
    switch (vKey) {
    case VK_PRIOR:
        return settings.enablePageUpDown;
    case VK_TAB:
        return settings.enableTabPage && shift;
    case VK_OEM_MINUS:
        return settings.enableMinusEqualsPage;
    case VK_OEM_COMMA:
        return settings.enableCommaPeriodPage;
    case VK_OEM_4:
        return settings.enableBracketPage;
    default:
        return false;
    }
}

bool IsPageKey(UINT vKey, const PinyinSettings& settings) {
    return IsNextPageKey(vKey, false, settings) ||
           IsPreviousPageKey(vKey, false, settings) ||
           (vKey == VK_TAB && settings.enableTabPage);
}

std::size_t Utf8PrefixWideCount(const std::string& text, std::size_t byteOffset) {
    if (byteOffset >= text.size()) return utf8ToWide(text).size();
    return utf8ToWide(text.substr(0, byteOffset)).size();
}

bool FlushAsyncMessages(HIMC himc, const std::vector<TRANSMSG>& messages) {
    if (!himc || messages.empty()) return true;
    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return false;
    const DWORD existing = imc->dwNumMsgBuf;
    if (existing > 1024 || messages.size() > 1024 ||
        existing + messages.size() > 4096) {
        ImmUnlockIMC(himc);
        return false;
    }
    const DWORD total = existing + static_cast<DWORD>(messages.size());
    const DWORD bytes = total * sizeof(TRANSMSG);
    HIMCC buffer = imc->hMsgBuf;
    buffer = buffer ? ImmReSizeIMCC(buffer, bytes) : ImmCreateIMCC(bytes);
    if (!buffer) {
        ImmUnlockIMC(himc);
        return false;
    }
    imc->hMsgBuf = buffer;
    auto* destination = static_cast<TRANSMSG*>(ImmLockIMCC(buffer));
    if (!destination) {
        ImmUnlockIMC(himc);
        return false;
    }
    for (std::size_t i = 0; i < messages.size(); ++i) {
        destination[existing + i] = messages[i];
    }
    imc->dwNumMsgBuf = total;
    HWND target = imc->hWnd;
    ImmUnlockIMCC(buffer);
    ImmUnlockIMC(himc);

    if (ImmGenerateMessage(himc)) return true;
    if (target && IsWindow(target)) {
        // Out-of-band messages (ImeSelect/Focus/NotifyIME) are dispatched
        // synchronously here so the host can read HIMC buffers before a
        // subsequent shutdown destroys them.
        for (const TRANSMSG& message : messages) {
            SendMessageW(target, message.message, message.wParam, message.lParam);
        }
    }
    return false;
}

} // namespace

Imm32Context::Imm32Context(HIMC himc) : himc_(himc) {}
Imm32Context::~Imm32Context() { Shutdown(false); }

bool Imm32Context::initialized() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return initialized_;
}

bool Imm32Context::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    return InitializeLocked();
}

bool Imm32Context::InitializeLocked() {
    if (initialized_) return true;
    if (!himc_) return false;

    EnsureLegacyEditorCompatibility();
    pinyin_paths::EnsurePinyinDataDirectoriesW();
    settings_ = PinyinSettings{};
    engine_.setSettings(&settings_);
    engine_.reloadSettings();
    engine_.init();
    const IpcEndpoint& endpoint = engine_.m_dict.endpoint();
    Imm32Trace("IMM32 dict endpoint=%ls ready=%ls",
               endpoint.mapping.c_str(), endpoint.ready_event.c_str());

    auto& resources = SharedResources();
    engine_.setSymbolsV(&resources.symbols_v);
    engine_.setSmartCandidates(&resources.smart_candidates);
    engine_.setPinyinTypoMap(&resources.typo_map);
    PrewarmConversion(settings_.conversion);

    ResetStateLocked();

    LPINPUTCONTEXT imc = ImmLockIMC(himc_);
    if (!imc) return false;
    imc->fOpen = TRUE;
    imc->fdwConversion |= IME_CMODE_NATIVE;
    if ((imc->fdwInit & INIT_COMPFORM) == 0) {
        imc->cfCompForm = {};
        imc->cfCompForm.dwStyle = CFS_DEFAULT;
        imc->fdwInit |= INIT_COMPFORM;
    }
    ImmUnlockIMC(himc_);

    initialized_ = true;
    Imm32Trace("IMM32 context initialized himc=%p", himc_);
    return true;
}

void Imm32Context::ResetStateLocked() {
    engine_.clear();
    composition_started_ = false;
    candidate_open_ = false;
    selected_page_offset_ = 0;
}

void Imm32Context::ShutdownLocked(bool saveUserDict) {
    if (initialized_) {
        if (saveUserDict) engine_.saveUserDict();
        engine_.shutdown();
        initialized_ = false;
    }
    composition_started_ = false;
    candidate_open_ = false;
    selected_page_offset_ = 0;
    DestroyCandidateBuffer(himc_);
    DestroyCompositionBuffer(himc_);
}

void Imm32Context::Shutdown(bool saveUserDict) {
    std::lock_guard<std::mutex> lock(mutex_);
    ShutdownLocked(saveUserDict);
}

bool Imm32Context::Select(bool select) {
    if (select) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!InitializeLocked()) return false;
        if (LPINPUTCONTEXT imc = ImmLockIMC(himc_)) {
            imc->fOpen = TRUE;
            imc->fdwConversion |= IME_CMODE_NATIVE;
            ImmUnlockIMC(himc_);
        }
        Imm32Trace("IMM32 ImeSelect(TRUE) himc=%p", himc_);
        return true;
    }

    std::vector<TRANSMSG> messages;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) CancelCompositionLocked(messages);
    }
    if (!messages.empty()) FlushAsyncMessages(himc_, messages);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (LPINPUTCONTEXT imc = ImmLockIMC(himc_)) {
            imc->fOpen = FALSE;
            ImmUnlockIMC(himc_);
        }
        ShutdownLocked(true);
    }
    Imm32Trace("IMM32 ImeSelect(FALSE) himc=%p", himc_);
    return true;
}

bool Imm32Context::SetActiveContext(bool focus) {
    if (!focus) {
        std::vector<TRANSMSG> messages;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (initialized_ && (composition_started_ || engine_.hasInput())) {
                CancelCompositionLocked(messages);
            }
        }
        if (!messages.empty()) FlushAsyncMessages(himc_, messages);
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ && !InitializeLocked()) return false;
    Imm32Trace("IMM32 ImeSetActiveContext(TRUE) himc=%p", himc_);
    return true;
}
bool Imm32Context::IsOpenLocked() const {
    LPINPUTCONTEXT imc = ImmLockIMC(himc_);
    if (!imc) return false;
    const bool open = imc->fOpen != FALSE;
    ImmUnlockIMC(himc_);
    return open;
}

bool Imm32Context::IsChineseModeLocked() const {
    LPINPUTCONTEXT imc = ImmLockIMC(himc_);
    if (!imc) return true;
    const bool chinese = (imc->fdwConversion & IME_CMODE_NATIVE) != 0;
    ImmUnlockIMC(himc_);
    return chinese;
}

void Imm32Context::SetConversionModeLocked(bool chinese) {
    LPINPUTCONTEXT imc = ImmLockIMC(himc_);
    if (!imc) return;
    if (chinese) {
        imc->fdwConversion |= IME_CMODE_NATIVE;
    } else {
        imc->fdwConversion &= ~IME_CMODE_NATIVE;
    }
    ImmUnlockIMC(himc_);
}

void Imm32Context::UpdateCandidatePositionLocked(
    std::vector<TRANSMSG>* messages) {
    LPINPUTCONTEXT imc = ImmLockIMC(himc_);
    if (!imc) return;
    CANDIDATEFORM form = {};
    form.dwIndex = kCandidateListIndex;
    bool havePoint = false;
    POINT point = {};
    if (imc->hWnd && IsWindow(imc->hWnd)) {
        if (GetCaretPos(&point)) {
            ClientToScreen(imc->hWnd, &point);
            havePoint = true;
        } else if (GetCursorPos(&point)) {
            havePoint = true;
        }
    } else if (GetCursorPos(&point)) {
        havePoint = true;
    }
    form.dwStyle = havePoint ? CFS_CANDIDATEPOS : CFS_DEFAULT;
    if (havePoint) form.ptCurrentPos = point;
    imc->cfCandForm[kCandidateListIndex] = form;
    ImmUnlockIMC(himc_);
    if (messages) {
        AppendMessage(*messages, WM_IME_NOTIFY, IMN_SETCANDIDATEPOS,
                      kCandidateListMask);
    }
}

std::wstring Imm32Context::ConvertForDisplayWideLocked(
    const std::wstring& text, bool vMode) const {
    if (vMode || text.empty() || settings_.conversion == ChineseConversion::None) {
        return text;
    }
    return SharedResources().opencc.convertWide(text, settings_.conversion);
}

std::wstring Imm32Context::ConvertForDisplayLocked(const std::string& utf8,
                                                   bool vMode) const {
    return ConvertForDisplayWideLocked(utf8ToWide(utf8), vMode);
}

CompositionState Imm32Context::BuildCompositionStateLocked(
    const std::wstring* resultText, bool /*resultIsFinal*/) const {
    CompositionState state;
    if (engine_.hasInput()) {
        const DisplayProjection& projection = engine_.session().displayProjection();
        state.composition_text = utf8ToWide(projection.text);
        state.cursor_position = Utf8PrefixWideCount(
            projection.text, projection.cursor_offset);
        state.attributes.assign(state.composition_text.size(), ATTR_INPUT);
        state.active = true;

        const std::size_t wideLength = state.composition_text.size();
        if (wideLength > 0) {
            std::vector<DWORD> clauses;
            clauses.push_back(0);
            for (const DisplaySegment& segment : projection.segments) {
                const DWORD begin = static_cast<DWORD>(
                    Utf8PrefixWideCount(projection.text, segment.display_begin));
                if (!clauses.empty() && begin > clauses.back() && begin < wideLength) {
                    clauses.push_back(begin);
                }
            }
            if (clauses.back() != wideLength) {
                clauses.push_back(static_cast<DWORD>(wideLength));
            }
            state.clauses = std::move(clauses);
        }
    }
    if (resultText != nullptr) {
        state.result_text = *resultText;
        if (!state.result_text.empty()) {
            state.result_clauses = {
                0, static_cast<DWORD>(state.result_text.size())};
        }
    }
    return state;
}

Imm32Context::CandidateView Imm32Context::BuildCandidateViewLocked() const {
    CandidateView view;
    const PinyinEngine::CandidateSnapshot snapshot = engine_.candidateSnapshot();
    view.total_count = static_cast<int>(snapshot.candidates.size());
    view.page_size = std::max(1, snapshot.page_size);
    view.v_mode = snapshot.v_mode;
    if (view.total_count <= 0) return view;

    const int pageCount = (view.total_count + view.page_size - 1) / view.page_size;
    const int pageIndex = std::clamp(
        snapshot.page_index, 0, std::max(0, pageCount - 1));
    view.page_start = pageIndex * view.page_size;
    view.page_count = std::min(view.page_size, view.total_count - view.page_start);

    view.texts.reserve(snapshot.candidates.size());
    for (const CandidateMeta& candidate : snapshot.candidates) {
        std::wstring text = utf8ToWide(candidate.text);
        if (!view.v_mode) text = ConvertForDisplayWideLocked(text, false);
        view.texts.push_back(std::move(text));
    }

    const int offset = std::clamp(
        selected_page_offset_, 0, std::max(0, view.page_count - 1));
    view.selection = view.page_start + offset;
    return view;
}

bool Imm32Context::WriteCandidateViewLocked(const CandidateView& view) {
    CandidateListState state;
    state.candidates = view.texts;
    state.selection = view.selection;
    state.page_start = view.page_start;
    state.page_size = view.page_size;
    return WriteCandidateList(himc_, state);
}

void Imm32Context::AppendStartIfNeededLocked(std::vector<TRANSMSG>& messages) {
    if (composition_started_) return;
    composition_started_ = true;
    AppendMessage(messages, WM_IME_STARTCOMPOSITION, 0, 0);
}

void Imm32Context::RefreshCompositionLocked(std::vector<TRANSMSG>& messages,
                                            bool compositionChanged) {
    if (!engine_.hasInput()) {
        CancelCompositionLocked(messages);
        return;
    }

    Imm32Trace("IMM32 refresh raw=%s candidates=%zu first=%s",
               engine_.rawInput().c_str(), engine_.m_candidates.size(),
               engine_.m_candidates.empty() ? "" : engine_.m_candidates.front().text.c_str());
    const bool hadCandidate = candidate_open_;
    const CompositionState composition =
        BuildCompositionStateLocked(nullptr, false);
    WriteComposition(himc_, composition);
    AppendStartIfNeededLocked(messages);

    if (compositionChanged) {
        AppendMessage(messages, WM_IME_COMPOSITION, 0,
                      GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS);
    }

    CandidateView view = BuildCandidateViewLocked();
    if (!view.texts.empty() && !WriteCandidateViewLocked(view)) {
        ClearCandidateList(himc_);
        view.texts.clear();
    }

    if (!view.texts.empty()) {
        candidate_open_ = true;
        if (!hadCandidate) {
            AppendMessage(messages, WM_IME_NOTIFY, IMN_OPENCANDIDATE,
                          kCandidateListMask);
            UpdateCandidatePositionLocked(&messages);
        } else if (compositionChanged) {
            AppendMessage(messages, WM_IME_NOTIFY, IMN_CHANGECANDIDATE,
                          kCandidateListMask);
        }
    } else {
        ClearCandidateList(himc_);
        candidate_open_ = false;
        if (hadCandidate) {
            AppendMessage(messages, WM_IME_NOTIFY, IMN_CLOSECANDIDATE,
                          kCandidateListMask);
        }
    }
}

void Imm32Context::RefreshCandidatesOnlyLocked(std::vector<TRANSMSG>& messages) {
    const bool hadCandidate = candidate_open_;
    CandidateView view = BuildCandidateViewLocked();
    if (view.texts.empty() || !WriteCandidateViewLocked(view)) {
        ClearCandidateList(himc_);
        candidate_open_ = false;
        if (hadCandidate) {
            AppendMessage(messages, WM_IME_NOTIFY, IMN_CLOSECANDIDATE,
                          kCandidateListMask);
        }
        return;
    }
    candidate_open_ = true;
    AppendMessage(messages, WM_IME_NOTIFY,
                  hadCandidate ? IMN_CHANGECANDIDATE : IMN_OPENCANDIDATE,
                  kCandidateListMask);
    if (!hadCandidate) UpdateCandidatePositionLocked(&messages);
}

void Imm32Context::CancelCompositionLocked(std::vector<TRANSMSG>& messages) {
    const bool wasStarted = composition_started_;
    const bool wasCandidateOpen = candidate_open_;
    engine_.clear();
    ClearCandidateList(himc_);
    ClearCompositionBuffer(himc_);
    composition_started_ = false;
    candidate_open_ = false;
    selected_page_offset_ = 0;
    if (wasStarted) {
        AppendMessage(messages, WM_IME_ENDCOMPOSITION, 0, 0);
    }
    if (wasCandidateOpen) {
        AppendMessage(messages, WM_IME_NOTIFY, IMN_CLOSECANDIDATE,
                      kCandidateListMask);
    }
}
bool Imm32Context::CommitCandidateGlobalLocked(
    int globalIndex, std::vector<TRANSMSG>& messages) {
    if (!engine_.hasInput()) return false;
    const PinyinEngine::CandidateSnapshot snapshot = engine_.candidateSnapshot();
    if (globalIndex < 0 ||
        globalIndex >= static_cast<int>(snapshot.candidates.size())) {
        return false;
    }
    const bool vMode = snapshot.v_mode;
    const auto plan = engine_.prepareCandidateCommitGlobal(globalIndex);
    if (!plan) return false;

    const std::wstring committed =
        ConvertForDisplayLocked(plan->confirmed_text, vMode);
    const bool partial = plan->partial;
    if (!engine_.applyCandidateCommit(*plan)) return false;
    selected_page_offset_ = 0;
    Imm32Trace("IMM32 commit candidate index=%d partial=%d chars=%zu",
               globalIndex, partial ? 1 : 0, committed.size());

    if (partial && engine_.hasInput()) {
        const CompositionState composition =
            BuildCompositionStateLocked(&committed, false);
        WriteComposition(himc_, composition);
        AppendStartIfNeededLocked(messages);
        AppendMessage(messages, WM_IME_COMPOSITION, 0,
                      GCS_RESULTSTR | GCS_COMPSTR | GCS_COMPATTR |
                          GCS_COMPCLAUSE | GCS_CURSORPOS);
        RefreshCandidatesOnlyLocked(messages);
        return true;
    }

    CompositionState finalState;
    finalState.result_text = committed;
    if (!committed.empty()) {
        finalState.result_clauses = {
            0, static_cast<DWORD>(committed.size())};
    }
    WriteComposition(himc_, finalState);
    const bool hadCandidate = candidate_open_;
    ClearCandidateList(himc_);
    if (!committed.empty()) {
        AppendMessage(messages, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    }
    if (composition_started_) {
        AppendMessage(messages, WM_IME_ENDCOMPOSITION, 0, 0);
    }
    if (hadCandidate) {
        AppendMessage(messages, WM_IME_NOTIFY, IMN_CLOSECANDIDATE,
                      kCandidateListMask);
    }
    composition_started_ = false;
    candidate_open_ = false;
    selected_page_offset_ = 0;
    return true;
}

bool Imm32Context::CommitSelectedOrRawLocked(std::vector<TRANSMSG>& messages) {
    if (!engine_.hasInput()) return false;
    const PinyinEngine::CandidateSnapshot snapshot = engine_.candidateSnapshot();
    if (!snapshot.candidates.empty()) {
        const int pageSize = std::max(1, snapshot.page_size);
        const int pageCount =
            (static_cast<int>(snapshot.candidates.size()) + pageSize - 1) / pageSize;
        const int pageIndex = std::clamp(
            snapshot.page_index, 0, std::max(0, pageCount - 1));
        const int pageStart = pageIndex * pageSize;
        const int itemsOnPage = std::min(
            pageSize, static_cast<int>(snapshot.candidates.size()) - pageStart);
        const int offset = std::clamp(
            selected_page_offset_, 0, std::max(0, itemsOnPage - 1));
        return CommitCandidateGlobalLocked(pageStart + offset, messages);
    }
    return CommitRawLocked(messages);
}

bool Imm32Context::CommitRawLocked(std::vector<TRANSMSG>& messages) {
    if (!engine_.hasInput()) return false;
    std::string raw = engine_.rawInput();
    raw.erase(std::remove(raw.begin(), raw.end(), '\''), raw.end());
    engine_.clear();

    CompositionState finalState;
    finalState.result_text = utf8ToWide(raw);
    if (!finalState.result_text.empty()) {
        finalState.result_clauses = {
            0, static_cast<DWORD>(finalState.result_text.size())};
    }
    WriteComposition(himc_, finalState);
    const bool hadCandidate = candidate_open_;
    ClearCandidateList(himc_);
    if (!finalState.result_text.empty()) {
        AppendMessage(messages, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    }
    if (composition_started_) {
        AppendMessage(messages, WM_IME_ENDCOMPOSITION, 0, 0);
    }
    if (hadCandidate) {
        AppendMessage(messages, WM_IME_NOTIFY, IMN_CLOSECANDIDATE,
                      kCandidateListMask);
    }
    composition_started_ = false;
    candidate_open_ = false;
    selected_page_offset_ = 0;
    Imm32Trace("IMM32 raw commit chars=%zu", finalState.result_text.size());
    return true;
}

bool Imm32Context::MoveSelectionLocked(int delta,
                                       std::vector<TRANSMSG>& messages) {
    CandidateView view = BuildCandidateViewLocked();
    if (view.page_count <= 1) return false;
    const int current = std::clamp(
        selected_page_offset_, 0, std::max(0, view.page_count - 1));
    int next = current;
    if (delta > 0) {
        next = (current + 1) % view.page_count;
    } else if (delta < 0) {
        next = (current + view.page_count - 1) % view.page_count;
    }
    if (next == current) return false;
    selected_page_offset_ = next;
    view.selection = view.page_start + next;
    if (!WriteCandidateViewLocked(view)) return false;
    AppendMessage(messages, WM_IME_NOTIFY, IMN_CHANGECANDIDATE,
                  kCandidateListMask);
    return true;
}

bool Imm32Context::ChangePageLocked(bool next,
                                    std::vector<TRANSMSG>& messages) {
    const PinyinEngine::CandidateSnapshot before = engine_.candidateSnapshot();
    if (before.candidates.empty()) return false;
    const int previousPage = before.page_index;
    if (next) {
        engine_.nextPage();
    } else {
        engine_.prevPage();
    }
    const PinyinEngine::CandidateSnapshot after = engine_.candidateSnapshot();
    if (after.page_index == previousPage) return false;
    selected_page_offset_ = 0;
    RefreshCandidatesOnlyLocked(messages);
    return true;
}

bool Imm32Context::MoveCompositionCursorLocked(
    bool right, std::vector<TRANSMSG>& messages) {
    const bool moved = right ? engine_.moveRight() : engine_.moveLeft();
    if (!moved) return false;
    const CompositionState composition =
        BuildCompositionStateLocked(nullptr, false);
    WriteComposition(himc_, composition);
    AppendMessage(messages, WM_IME_COMPOSITION, 0, GCS_CURSORPOS);
    return true;
}

bool Imm32Context::ToggleChineseModeLocked(std::vector<TRANSMSG>& messages) {
    if (composition_started_ || engine_.hasInput()) {
        if (!CommitSelectedOrRawLocked(messages)) {
            CancelCompositionLocked(messages);
        }
    }
    const bool next = !IsChineseModeLocked();
    SetConversionModeLocked(next);
    AppendMessage(messages, WM_IME_NOTIFY, IMN_SETCONVERSIONMODE, 0);
    Imm32Trace("IMM32 conversion mode native=%d", next ? 1 : 0);
    return true;
}

bool Imm32Context::HandlePageKeyLocked(UINT vKey, bool shift,
                                       std::vector<TRANSMSG>& messages) {
    if (!engine_.hasInput()) return false;
    if (IsNextPageKey(vKey, shift, settings_)) {
        return ChangePageLocked(true, messages);
    }
    if (IsPreviousPageKey(vKey, shift, settings_)) {
        return ChangePageLocked(false, messages);
    }
    return false;
}
bool Imm32Context::WantsKey(UINT vKey, LPARAM lKeyData,
                            const BYTE* keyState) const {
    bool open = false;
    DWORD conversion = 0;
    bool initialized = false;
    bool hasInput = false;
    bool hasCandidates = false;
    bool shift = false;
    bool ctrl = false;
    bool alt = false;
    bool win = false;
    const char* reason = "none";

    const auto finish = [&](bool result) {
        Imm32Trace(
            "IMM32 WantsKey vk=0x%02X lParam=0x%08lX open=%d conversion=0x%lX "
            "initialized=%d input=%d candidates=%d shift=%d ctrl=%d alt=%d "
            "win=%d -> %d (%s)",
            static_cast<unsigned>(vKey), static_cast<unsigned long>(lKeyData),
            open ? 1 : 0, static_cast<unsigned long>(conversion),
            initialized ? 1 : 0, hasInput ? 1 : 0, hasCandidates ? 1 : 0,
            shift ? 1 : 0, ctrl ? 1 : 0, alt ? 1 : 0, win ? 1 : 0,
            result ? 1 : 0, reason);
        return result;
    };

    if (!himc_ || !keyState) {
        reason = "invalid";
        return finish(false);
    }
    // Key-up must be rejected before touching IME state, and tracing it adds
    // only noise to the keyboard chain.
    if (IsKeyUpEvent(lKeyData)) return false;

    if (LPINPUTCONTEXT imc = ImmLockIMC(himc_)) {
        open = imc->fOpen != FALSE;
        conversion = imc->fdwConversion;
        ImmUnlockIMC(himc_);
    } else {
        reason = "imm-lock-failed";
        return finish(false);
    }

    shift = ShiftDown(keyState);
    ctrl = CtrlDown(keyState);
    alt = AltDown(keyState);
    win = WinDown(keyState);

    if (open && vKey == VK_SPACE && ctrl && !alt && !win) {
        reason = "toggle-chinese-mode";
        return finish(true);
    }
    if (!open) {
        reason = "closed";
        return finish(false);
    }
    if (ctrl || alt || win) {
        reason = "modifier";
        return finish(false);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    initialized = initialized_;
    hasInput = engine_.hasInput();
    hasCandidates = !engine_.m_candidates.empty();
    if (!initialized) {
        reason = "not-initialized";
        return finish(false);
    }

    const bool chinese = (conversion & IME_CMODE_NATIVE) != 0;
    if (hasInput) {
        if (vKey >= 'A' && vKey <= 'Z') {
            reason = "letter-during-composition";
            return finish(!shift && !CapsLockOn(keyState));
        }
        if (vKey == VK_OEM_7) {
            reason = "apostrophe-during-composition";
            return finish(true);
        }
        if (vKey == VK_BACK || vKey == VK_DELETE || vKey == VK_ESCAPE ||
            vKey == VK_SPACE || vKey == VK_RETURN ||
            vKey == VK_LEFT || vKey == VK_RIGHT) {
            reason = "edit-or-commit-during-composition";
            return finish(true);
        }
        if (vKey == VK_PRIOR || vKey == VK_NEXT || vKey == VK_TAB ||
            vKey == VK_UP || vKey == VK_DOWN) {
            reason = "navigation-during-composition";
            return finish(hasCandidates);
        }
        if (vKey >= '1' && vKey <= '9') {
            reason = "digit-during-composition";
            return finish(hasCandidates);
        }
        if (IsPageKey(vKey, settings_)) {
            reason = "page-during-composition";
            return finish(hasCandidates);
        }
        reason = "unhandled-during-composition";
        return finish(false);
    }

    if (!chinese) {
        reason = "native-mode-off";
        return finish(false);
    }
    if (vKey >= 'A' && vKey <= 'Z') {
        reason = "letter-start-composition";
        return finish(!shift && !CapsLockOn(keyState));
    }
    reason = "unhandled-idle";
    return finish(false);
}

UINT Imm32Context::TranslateKey(UINT vKey, UINT /*scanCode*/,
                                const BYTE* keyState,
                                LPTRANSMSGLIST lpTransBuf, UINT /*fuState*/) {
    if (!lpTransBuf || !keyState) return 0;

    std::vector<TRANSMSG> messages;
    messages.reserve(16);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_ && !InitializeLocked()) {
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }

        const bool shift = ShiftDown(keyState);
        const bool ctrl = CtrlDown(keyState);
        const bool alt = AltDown(keyState);
        const bool win = WinDown(keyState);

        if (IsOpenLocked() && vKey == VK_SPACE && ctrl && !alt && !win) {
            ToggleChineseModeLocked(messages);
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }

        const bool open = IsOpenLocked();
        if (!open || ctrl || alt || win) {
            if (!open && (composition_started_ || engine_.hasInput())) {
                CancelCompositionLocked(messages);
            }
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }

        const bool chinese = IsChineseModeLocked();
        const bool hasInput = engine_.hasInput();
        if (!chinese && !hasInput) {
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }
        if (!chinese && hasInput) {
            CommitRawLocked(messages);
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }

        if (!hasInput) {
            if (vKey >= 'A' && vKey <= 'Z' && !shift &&
                !CapsLockOn(keyState)) {
                engine_.addChar(static_cast<char>(vKey - 'A' + 'a'));
                selected_page_offset_ = 0;
                RefreshCompositionLocked(messages, true);
            }
            return CopyMessagesToTransBuffer(lpTransBuf, messages);
        }
        // The composition is active. Only the keys accepted by ImeProcessKey
        // reach this point in a normal IMM32 host, but validate again here for
        // hosts that call ImeToAsciiEx directly.
        if (vKey >= 'A' && vKey <= 'Z') {
            if (!shift && !CapsLockOn(keyState)) {
                engine_.addChar(static_cast<char>(vKey - 'A' + 'a'));
                selected_page_offset_ = 0;
                RefreshCompositionLocked(messages, true);
            }
        } else if (vKey == VK_OEM_7) {
            if (engine_.insertBoundary()) {
                selected_page_offset_ = 0;
                RefreshCompositionLocked(messages, true);
            }
        } else if (vKey == VK_BACK) {
            engine_.backspace();
            selected_page_offset_ = 0;
            if (!engine_.hasInput()) {
                CancelCompositionLocked(messages);
            } else {
                RefreshCompositionLocked(messages, true);
            }
        } else if (vKey == VK_DELETE) {
            engine_.deleteForward();
            selected_page_offset_ = 0;
            if (!engine_.hasInput()) {
                CancelCompositionLocked(messages);
            } else {
                RefreshCompositionLocked(messages, true);
            }
        } else if (vKey == VK_ESCAPE) {
            CancelCompositionLocked(messages);
        } else if (vKey == VK_SPACE) {
            if (!engine_.m_candidates.empty()) {
                CommitSelectedOrRawLocked(messages);
            } else {
                CommitRawLocked(messages);
            }
        } else if (vKey == VK_RETURN) {
            CommitRawLocked(messages);
        } else if (vKey >= '1' && vKey <= '9') {
            const PinyinEngine::CandidateSnapshot snapshot =
                engine_.candidateSnapshot();
            if (!snapshot.candidates.empty()) {
                const int pageSize = std::max(1, snapshot.page_size);
                const int globalIndex =
                    snapshot.page_index * pageSize + static_cast<int>(vKey - '1');
                if (globalIndex >= 0 &&
                    globalIndex < static_cast<int>(snapshot.candidates.size())) {
                    CommitCandidateGlobalLocked(globalIndex, messages);
                }
            }
        } else if (vKey == VK_PRIOR || vKey == VK_NEXT || vKey == VK_TAB ||
                   IsPageKey(vKey, settings_)) {
            HandlePageKeyLocked(vKey, shift, messages);
        } else if (vKey == VK_UP) {
            MoveSelectionLocked(-1, messages);
        } else if (vKey == VK_DOWN) {
            MoveSelectionLocked(1, messages);
        } else if (vKey == VK_LEFT || vKey == VK_RIGHT) {
            MoveCompositionCursorLocked(vKey == VK_RIGHT, messages);
        }
    }

    const UINT count = CopyMessagesToTransBuffer(lpTransBuf, messages);
    Imm32Trace("IMM32 ImeToAsciiEx vk=0x%02X messages=%u",
               static_cast<unsigned>(vKey), count);
    return count;
}

bool Imm32Context::Notify(DWORD action, DWORD index, DWORD value) {
    std::vector<TRANSMSG> messages;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return true;

        if (action == NI_COMPOSITIONSTR) {
            if (index == CPS_COMPLETE) {
                if (engine_.hasInput()) CommitSelectedOrRawLocked(messages);
            } else if (index == CPS_CANCEL || index == CPS_REVERT) {
                if (composition_started_ || engine_.hasInput()) {
                    CancelCompositionLocked(messages);
                }
            } else if (index == CPS_CONVERT) {
                if (engine_.hasInput()) RefreshCompositionLocked(messages, true);
            }
        } else if (action == NI_CLOSECANDIDATE) {
            if (candidate_open_) {
                ClearCandidateList(himc_);
                candidate_open_ = false;
            }
        } else if (action == NI_CONTEXTUPDATED) {
            if (value == IMC_SETOPENSTATUS && !IsOpenLocked() &&
                (composition_started_ || engine_.hasInput())) {
                CancelCompositionLocked(messages);
            }
        }
    }
    if (!messages.empty()) FlushAsyncMessages(himc_, messages);
    return true;
}

bool Imm32Context::SetCompositionString(DWORD index, const void* comp,
                                        DWORD compLen, const void* /*read*/,
                                        DWORD /*readLen*/) {
    if (index != SCS_SETSTR && index != SCS_CHANGEATTR &&
        index != SCS_CHANGECLAUSE) {
        return false;
    }

    std::wstring requested;
    if (index == SCS_SETSTR && comp != nullptr && compLen > 0) {
        // PinyinIME advertises IME_PROP_UNICODE; ImmSetCompositionStringW
        // passes a UTF-16 string whose length is a WCHAR count.
        const auto* wide = static_cast<const wchar_t*>(comp);
        requested.assign(wide, wide + compLen);
        for (wchar_t ch : requested) {
            if ((ch >= L'a' && ch <= L'z') ||
                (ch >= L'A' && ch <= L'Z') || ch == L'\'') {
                continue;
            }
            // Arbitrary converted/reconverted text is not owned by the
            // PinyinEngine and must be rejected without partial mutation.
            return false;
        }
    }

    std::vector<TRANSMSG> messages;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) return false;

        if (index == SCS_SETSTR && requested.empty()) {
            if (composition_started_ || engine_.hasInput()) {
                CancelCompositionLocked(messages);
            }
        } else if (index == SCS_SETSTR) {
            engine_.clear();
            selected_page_offset_ = 0;
            for (wchar_t ch : requested) {
                if (ch == L'\'') {
                    engine_.insertBoundary();
                } else {
                    engine_.addChar(static_cast<char>(
                        (ch >= L'A' && ch <= L'Z') ? ch - L'A' + L'a' : ch));
                }
            }
            if (engine_.hasInput()) {
                RefreshCompositionLocked(messages, true);
            } else {
                CancelCompositionLocked(messages);
            }
        } else if (engine_.hasInput()) {
            // Attributes and clauses are derived from InputSession; regenerate
            // them from the authoritative engine state.
            RefreshCompositionLocked(messages, true);
        }
    }
    if (!messages.empty()) FlushAsyncMessages(himc_, messages);
    return true;
}

// ---------------------------------------------------------------------------
// HIMC registry
// ---------------------------------------------------------------------------

Imm32Manager& Imm32Manager::Instance() {
    static Imm32Manager* manager = new Imm32Manager();
    return *manager;
}

std::shared_ptr<Imm32Context> Imm32Manager::GetOrCreate(HIMC himc) {
    if (!himc) return nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = contexts_.find(himc);
        if (it != contexts_.end()) return it->second;
    }

    auto context = std::make_shared<Imm32Context>(himc);
    if (!context->Initialize()) return nullptr;

    std::lock_guard<std::mutex> lock(mutex_);
    auto [it, inserted] = contexts_.emplace(himc, context);
    return inserted ? context : it->second;
}

std::shared_ptr<Imm32Context> Imm32Manager::Find(HIMC himc) const {
    if (!himc) return nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = contexts_.find(himc);
    return it == contexts_.end() ? nullptr : it->second;
}

bool Imm32Manager::Select(HIMC himc, bool select) {
    if (!himc) return false;
    if (select) {
        auto context = GetOrCreate(himc);
        return context && context->Select(true);
    }

    std::shared_ptr<Imm32Context> context;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = contexts_.find(himc);
        if (it != contexts_.end()) {
            context = it->second;
            contexts_.erase(it);
        }
    }
    if (!context) return true;
    return context->Select(false);
}

bool Imm32Manager::SetActiveContext(HIMC himc, bool focus) {
    if (!himc) return !focus;
    if (focus) {
        auto context = GetOrCreate(himc);
        return context && context->SetActiveContext(true);
    }
    auto context = Find(himc);
    if (!context) return true;
    return context->SetActiveContext(false);
}

UINT Imm32Manager::TranslateKey(UINT vKey, UINT scanCode,
                                const BYTE* keyState,
                                LPTRANSMSGLIST lpTransBuf, UINT fuState,
                                HIMC himc) {
    auto context = GetOrCreate(himc);
    if (!context) return 0;
    return context->TranslateKey(vKey, scanCode, keyState, lpTransBuf, fuState);
}

bool Imm32Manager::WantsKey(HIMC himc, UINT vKey, LPARAM lKeyData,
                            const BYTE* keyState) const {
    auto context = Find(himc);
    if (!context) return false;
    return context->WantsKey(vKey, lKeyData, keyState);
}

bool Imm32Manager::Notify(HIMC himc, DWORD action, DWORD index, DWORD value) {
    auto context = Find(himc);
    if (!context) return true;
    return context->Notify(action, index, value);
}

bool Imm32Manager::SetCompositionString(HIMC himc, DWORD index,
                                        const void* comp, DWORD compLen,
                                        const void* read, DWORD readLen) {
    auto context = Find(himc);
    if (!context) return false;
    return context->SetCompositionString(index, comp, compLen, read, readLen);
}

void Imm32Manager::Remove(HIMC himc, bool saveUserDict) {
    std::shared_ptr<Imm32Context> context;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = contexts_.find(himc);
        if (it != contexts_.end()) {
            context = it->second;
            contexts_.erase(it);
        }
    }
    if (context) context->Shutdown(saveUserDict);
}

void Imm32Manager::ShutdownAll() {
    std::unordered_map<HIMC, std::shared_ptr<Imm32Context>> contexts;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        contexts.swap(contexts_);
    }
    for (auto& entry : contexts) {
        if (entry.second) entry.second->Shutdown(true);
    }
}

} // namespace pinyin_imm32
