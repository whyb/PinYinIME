// dll/candidate_meta.h — Structured candidate metadata produced by the decoder
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

enum class CandidateType : std::uint8_t {
    FullSentence,
    Prefix,
    Fallback,
};

// Legacy candidates and mixed mode-3 candidates share CandidateMeta but keep
// an explicit source/kind so mixed matches can never masquerade as legacy exact
// words during ranking, dedupe or partial-commit checks.
enum class CandidateSource : std::uint8_t {
    Legacy = 0,
    Mixed = 1,
};

enum class CandidateMatchKind : std::uint8_t {
    Legacy = 0,
    MixedDictionaryWord = 1,
    MixedComposedSentence = 2,
    MixedPrefix = 3,
};

enum class CandidateSearchStatus : std::uint8_t {
    Complete = 0,
    Partial = 1,
    Deferred = 2,
    Unavailable = 3,
};

struct CandidateSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    bool valid = false;
};

struct CandidateScoreDetail {
    std::int64_t system_frequency = 0;
    std::int64_t user_frequency = 0;
    double system_frequency_score = 0.0;
    double user_frequency_score = 0.0;
    double path_score = 0.0;
    double context_score = 0.0;
    double total_score = 0.0;
    int token_count = 0;
    // Direct dictionary completions carry their visible UTF-8 character count
    // so prefix predictions can be grouped by completion distance before
    // frequency is compared. Lattice compositions leave this at zero.
    int completion_character_count = 0;
    bool predictive_completion = false;
    bool direct_dictionary_completion = false;
    bool continuation_exact = false;
};

struct CandidateMeta {
    std::string text;
    CandidateType type = CandidateType::Fallback;
    CandidateSpan consumed_raw;
    CandidateSpan consumed_syllable;
    CandidateScoreDetail score;
    std::uint64_t stable_id = 0;
    // Canonical pronunciation and true syllable boundaries for mixed candidates.
    // Legacy candidates leave these empty and keep their existing behavior.
    std::string canonical_key;
    std::string canonical_syllables;
    CandidateSource source = CandidateSource::Legacy;
    CandidateMatchKind match_kind = CandidateMatchKind::Legacy;
    CandidateSearchStatus search_status = CandidateSearchStatus::Complete;
    std::uint32_t search_flags = 0;
    // Preserves the Service matcher's already-ranked order across the IPC
    // boundary without widening the wire format. UINT32_MAX means the entry
    // was produced locally (for example by M4 learned-word recall).
    std::uint32_t mixed_source_rank = 0xFFFFFFFFu;
    // True for the bounded explicit-user-learning priority tier assembled from
    // mixed candidates with a matching user-dictionary frequency.
    bool mixed_user_priority = false;
    int initial_count = 0;
    // Smart emoji/others candidates are deterministic extras and must not be
    // persisted through the legacy learning path. Mixed candidates use the
    // canonical_key path instead and keep suppress_learning false.
    bool suppress_learning = false;
};

inline std::uint64_t MakeStableCandidateId(
    CandidateType type,
    const std::string& text,
    const CandidateSpan& raw,
    const CandidateSpan& syllable) {
    std::uint64_t hash = 1469598103934665603ull;
    auto appendByte = [&hash](std::uint8_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    appendByte(static_cast<std::uint8_t>(type));
    for (unsigned char ch : text) {
        appendByte(ch);
    }
    auto appendSize = [&appendByte](std::size_t value) {
        for (int i = 0; i < 8; ++i) {
            appendByte(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu));
        }
    };
    appendSize(raw.begin);
    appendSize(raw.end);
    appendSize(syllable.begin);
    appendSize(syllable.end);
    return hash;
}

