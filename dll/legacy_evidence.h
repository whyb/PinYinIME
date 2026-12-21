// dll/legacy_evidence.h — Evidence-driven gating for DLL-side mixed-pinyin queries.
//
// The legacy pipeline has several distinct result qualities. A non-empty
// candidate list is not enough to decide whether mixed decoding can help:
// complete full-pinyin exact words and whole-word abbreviation exact keys are
// high-confidence and must stay untouched, while prefix predictions and
// speculative composition are deliberately lower-confidence evidence.
#pragma once

#include <cstddef>
#include <cstdint>

enum class LegacyEvidenceKind : uint8_t {
    None = 0,
    ExactFullPinyin = 1,
    ExactAbbrev = 2,
    PrefixCompletion = 3,
    IncompleteTail = 4,
    CoherentComposition = 5,
    SpeculativeCompose = 6,
};

struct LegacyEvidenceInput {
    bool complete_key = false;
    bool incomplete_tail = false;
    bool has_exact_full = false;
    bool has_exact_abbrev = false;
    bool has_prefix_results = false;
    bool has_coherent_composition = false;
    bool has_speculative_composition = false;
    bool has_dp_fallback = false;
    bool has_fuzzy_fallback = false;
    std::size_t raw_length = 0;
    std::size_t best_full_raw_end = 0;
    std::size_t best_prefix_raw_end = 0;
};

struct LegacyEvidence {
    LegacyEvidenceKind kind = LegacyEvidenceKind::None;
    bool complete_key = false;
    bool incomplete_tail = false;
    bool has_exact_full = false;
    bool has_exact_abbrev = false;
    bool has_prefix_results = false;
    bool has_coherent_composition = false;
    bool has_speculative_composition = false;
    bool has_dp_fallback = false;
    bool has_fuzzy_fallback = false;
    std::size_t raw_length = 0;
    std::size_t best_full_raw_end = 0;
    std::size_t best_prefix_raw_end = 0;
};

inline LegacyEvidence ClassifyLegacyEvidence(const LegacyEvidenceInput& in) {
    LegacyEvidence out;
    out.complete_key = in.complete_key;
    out.incomplete_tail = in.incomplete_tail;
    out.has_exact_full = in.has_exact_full;
    out.has_exact_abbrev = in.has_exact_abbrev;
    out.has_prefix_results = in.has_prefix_results;
    out.has_coherent_composition = in.has_coherent_composition;
    out.has_speculative_composition = in.has_speculative_composition;
    out.has_dp_fallback = in.has_dp_fallback;
    out.has_fuzzy_fallback = in.has_fuzzy_fallback;
    out.raw_length = in.raw_length;
    out.best_full_raw_end = in.best_full_raw_end;
    out.best_prefix_raw_end = in.best_prefix_raw_end;

    if (in.complete_key && in.has_exact_full) {
        out.kind = LegacyEvidenceKind::ExactFullPinyin;
    } else if (!in.complete_key && in.has_exact_abbrev) {
        out.kind = LegacyEvidenceKind::ExactAbbrev;
    } else if (in.has_coherent_composition) {
        out.kind = LegacyEvidenceKind::CoherentComposition;
    } else if (in.has_prefix_results) {
        out.kind = in.incomplete_tail ? LegacyEvidenceKind::IncompleteTail
                                      : LegacyEvidenceKind::PrefixCompletion;
    } else if (in.has_speculative_composition) {
        out.kind = LegacyEvidenceKind::SpeculativeCompose;
    } else {
        out.kind = LegacyEvidenceKind::None;
    }
    return out;
}

// Pure gating policy shared by PinyinEngine and tests. DP/fuzzy fallback are
// recorded as diagnostics but do not protect the old interpretation because
// they are low-confidence and may be exactly what mixed decoding should fix.
inline bool ShouldQueryMixedPinyin(const LegacyEvidence& evidence,
                                   bool scheduling_enabled,
                                   bool full_pinyin_mode,
                                   bool v_mode_active,
                                   bool raw_empty,
                                   bool legacy_transport_healthy) {
    if (!scheduling_enabled || !full_pinyin_mode || v_mode_active ||
        raw_empty || !legacy_transport_healthy) {
        return false;
    }
    // Exact full-pinyin words and whole-word abbreviations are high-confidence
    // and must keep their historical priority. Coherent lattice compositions
    // are not an absolute block: a length-40 all-full input can produce a
    // coherent but wrong segmentation while the mixed sidecar has the correct
    // full-span path. Let CandidateAssembler compare coverage while preserving
    // the legacy-only order.
    return evidence.kind != LegacyEvidenceKind::ExactFullPinyin &&
           evidence.kind != LegacyEvidenceKind::ExactAbbrev;
}

inline const char* LegacyEvidenceKindName(LegacyEvidenceKind kind) {
    switch (kind) {
        case LegacyEvidenceKind::ExactFullPinyin: return "ExactFullPinyin";
        case LegacyEvidenceKind::ExactAbbrev: return "ExactAbbrev";
        case LegacyEvidenceKind::PrefixCompletion: return "PrefixCompletion";
        case LegacyEvidenceKind::IncompleteTail: return "IncompleteTail";
        case LegacyEvidenceKind::CoherentComposition: return "CoherentComposition";
        case LegacyEvidenceKind::SpeculativeCompose: return "SpeculativeCompose";
        case LegacyEvidenceKind::None: return "None";
        default: return "Unknown";
    }
}
