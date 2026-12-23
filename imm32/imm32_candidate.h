#pragma once
// imm32/imm32_candidate.h - CANDIDATEINFO/CANDIDATELIST writer for the
// traditional IMM32 backend.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <immdev.h>

#include <string>
#include <vector>

namespace pinyin_imm32 {

struct CandidateListState {
    std::vector<std::wstring> candidates;
    // Global indices within the complete CANDIDATELIST (not page-relative).
    int selection = 0;
    int page_start = 0;
    int page_size = 5;
};

// Writes a complete Unicode CANDIDATELIST into HIMC::hCandInfo. Every
// dwOffset entry is a byte offset relative to the start of that CANDIDATELIST.
bool WriteCandidateList(HIMC himc, const CandidateListState& state);

// Removes the candidate list from the input context (used on close/commit).
bool ClearCandidateList(HIMC himc);

// Releases the IMC candidate buffer entirely (used on unselect/destroy).
void DestroyCandidateBuffer(HIMC himc);

} // namespace pinyin_imm32