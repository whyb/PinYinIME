#pragma once
// imm32/imm32_context.h - per-HIMC traditional IMM32 input context and the
// process-wide HIMC session registry.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <immdev.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../dll/pinyin_engine.h"
#include "../shared/pinyin_settings.h"
#include "imm32_candidate.h"
#include "imm32_composition.h"

namespace pinyin_imm32 {

class Imm32Context {
public:
    explicit Imm32Context(HIMC himc);
    ~Imm32Context();

    Imm32Context(const Imm32Context&) = delete;
    Imm32Context& operator=(const Imm32Context&) = delete;

    HIMC himc() const { return himc_; }
    bool initialized() const;

    bool Initialize();
    bool Select(bool select);
    bool SetActiveContext(bool focus);

    // Read-only predicate called from ImeProcessKey. It never mutates
    // composition state or queries the dictionary service; optional
    // environment-gated tracing may be emitted.
    bool WantsKey(UINT vKey, LPARAM lKeyData, const BYTE* keyState) const;

    // Core translation entry point. Fills lpTransBuf with standard IMM32
    // messages, sets uMsgCount to the number written, and returns that count.
    UINT TranslateKey(UINT vKey, UINT scanCode, const BYTE* keyState,
                      LPTRANSMSGLIST lpTransBuf, UINT fuState);

    bool Notify(DWORD action, DWORD index, DWORD value);
    bool SetCompositionString(DWORD index, const void* comp, DWORD compLen,
                              const void* read, DWORD readLen);
    void Shutdown(bool saveUserDict);

private:
    struct CandidateView {
        std::vector<std::wstring> texts;
        int page_start = 0;
        int page_size = 5;
        int selection = 0;
        int page_count = 0;
        int total_count = 0;
        bool v_mode = false;
    };

    bool InitializeLocked();
    void ShutdownLocked(bool saveUserDict);
    void ResetStateLocked();
    void CancelCompositionLocked(std::vector<TRANSMSG>& messages);
    void RefreshCompositionLocked(std::vector<TRANSMSG>& messages,
                                  bool composition_changed);
    void RefreshCandidatesOnlyLocked(std::vector<TRANSMSG>& messages);
    CompositionState BuildCompositionStateLocked(
        const std::wstring* result_text, bool result_is_final) const;
    CandidateView BuildCandidateViewLocked() const;
    bool WriteCandidateViewLocked(const CandidateView& view);
    std::wstring ConvertForDisplayLocked(const std::string& utf8,
                                         bool v_mode) const;
    std::wstring ConvertForDisplayWideLocked(const std::wstring& text,
                                             bool v_mode) const;

    bool CommitCandidateGlobalLocked(int globalIndex,
                                     std::vector<TRANSMSG>& messages);
    bool CommitSelectedOrRawLocked(std::vector<TRANSMSG>& messages);
    bool CommitRawLocked(std::vector<TRANSMSG>& messages);
    bool MoveSelectionLocked(int delta, std::vector<TRANSMSG>& messages);
    bool ChangePageLocked(bool next, std::vector<TRANSMSG>& messages);
    bool MoveCompositionCursorLocked(bool right,
                                     std::vector<TRANSMSG>& messages);
    bool ToggleChineseModeLocked(std::vector<TRANSMSG>& messages);
    bool HandlePageKeyLocked(UINT vKey, bool shift,
                             std::vector<TRANSMSG>& messages);
    void SetConversionModeLocked(bool chinese);
    void UpdateCandidatePositionLocked(std::vector<TRANSMSG>* messages);
    bool IsChineseModeLocked() const;
    bool IsOpenLocked() const;
    void AppendStartIfNeededLocked(std::vector<TRANSMSG>& messages);

    HIMC himc_ = nullptr;
    mutable std::mutex mutex_;
    PinyinSettings settings_;
    PinyinEngine engine_;
    bool initialized_ = false;
    bool composition_started_ = false;
    bool candidate_open_ = false;
    int selected_page_offset_ = 0;
};

class Imm32Manager {
public:
    static Imm32Manager& Instance();

    std::shared_ptr<Imm32Context> GetOrCreate(HIMC himc);
    std::shared_ptr<Imm32Context> Find(HIMC himc) const;
    bool Select(HIMC himc, bool select);
    bool SetActiveContext(HIMC himc, bool focus);
    UINT TranslateKey(UINT vKey, UINT scanCode, const BYTE* keyState,
                      LPTRANSMSGLIST lpTransBuf, UINT fuState, HIMC himc);
    bool WantsKey(HIMC himc, UINT vKey, LPARAM lKeyData, const BYTE* keyState) const;
    bool Notify(HIMC himc, DWORD action, DWORD index, DWORD value);
    bool SetCompositionString(HIMC himc, DWORD index, const void* comp,
                              DWORD compLen, const void* read, DWORD readLen);
    void Remove(HIMC himc, bool saveUserDict);
    void ShutdownAll();

private:
    Imm32Manager() = default;
    mutable std::mutex mutex_;
    std::unordered_map<HIMC, std::shared_ptr<Imm32Context>> contexts_;
};

} // namespace pinyin_imm32