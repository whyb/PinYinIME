// test/test_prefix_candidates_dict.cpp — Real-dictionary prefix candidate checks
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "../dll/candidate_assembler.h"
#include "../dll/composition_controller.h"
#include "../dll/context_model.h"
#include "../dll/incremental_decoder.h"
#include "../dll/input_session.h"
#include "../dll/lattice_decoder.h"
#include "../dll/syllable_graph.h"
#include "../shared/dict_binary.h"
#include "../shared/ipc_protocol.h"
#include "../shared/pinyin_syllables.h"
#include "test_common.h"

namespace {

bool Contains(
    const std::vector<CandidateMeta>& candidates,
    const char* text,
    CandidateType type,
    std::size_t raw_end,
    std::size_t syllable_end) {
    for (const auto& candidate : candidates) {
        if (candidate.text == text &&
            candidate.type == type &&
            candidate.consumed_raw.end == raw_end &&
            candidate.consumed_syllable.end == syllable_end) {
            return true;
        }
    }
    return false;
}

const CandidateMeta* FindCandidate(
    const std::vector<CandidateMeta>& candidates,
    const char* text) {
    for (const auto& candidate : candidates) {
        if (candidate.text == text) return &candidate;
    }
    return nullptr;
}

std::size_t IndexOf(
    const std::vector<CandidateMeta>& candidates,
    const char* text) {
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].text == text) return i;
    }
    return candidates.size();
}

std::vector<CandidateMeta> Decode(
    const BinaryDictReader& reader,
    const std::string& key,
    const ContextState* context = nullptr) {
    SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph,
        24,
        64,
        [&reader](const std::string& lookup) {
            std::vector<LexiconEntry> entries;
            uint32_t count = 0;
            const DictFileEntry* found = reader.find(lookup, count);
            if (!found || count == 0) return entries;
            const uint32_t limit = (std::min)(count, 64u);
            entries.reserve(limit);
            for (uint32_t i = 0; i < limit; ++i) {
                const char* word = reader.getWord(found[i].word_offset);
                if (!word || word[0] == '\0') continue;
                entries.push_back({word, found[i].frequency, 0});
            }
            return entries;
        });
    if (context) {
        ContextModel::Apply(lattice.full_sentence, *context, key);
        ContextModel::Apply(lattice.prefixes, *context, key);
    }
    return CandidateAssembler::Assemble(std::move(lattice), {}, 24, 16, 48);
}

std::vector<LexiconEntry> LookupExact(
    const BinaryDictReader& reader,
    const std::string& key) {
    std::vector<LexiconEntry> entries;
    uint32_t count = 0;
    const DictFileEntry* found = reader.find(key, count);
    if (!found || count == 0) return entries;
    const uint32_t limit = (std::min)(count, 64u);
    entries.reserve(limit);
    for (uint32_t i = 0; i < limit; ++i) {
        const char* word = reader.getWord(found[i].word_offset);
        if (!word || word[0] == '\0') continue;
        entries.push_back({word, found[i].frequency, 0});
    }
    return entries;
}

std::vector<CandidateMeta> DecodeIncremental(
    IncrementalDecoder& decoder,
    const BinaryDictReader& reader,
    const std::string& key) {
    const LatticeResult lattice = decoder.decode(
        key, key.size(), {}, true, 1,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });
    return CandidateAssembler::Assemble(lattice, {}, 24, 16, 48);
}

std::vector<CandidateMeta> DecodeWithInputCompletions(
    const BinaryDictReader& reader,
    const std::string& key) {
    SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph,
        24,
        64,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });

    const auto segments = pinyin_syllables::Segment(key);
    const std::size_t syllable_count =
        (std::max)(static_cast<std::size_t>(1), segments.size());
    for (const auto& entry : reader.query(key, IPC_MAX_CANDIDATES)) {
        lattice.full_sentence.push_back(
            CandidateAssembler::MakeInputCompletion(
                entry.first, entry.second, key.size(), syllable_count, false));
    }
    return CandidateAssembler::Assemble(std::move(lattice), {}, 24, 16, 48);
}

void PrintFirst(const char* key, const std::vector<CandidateMeta>& candidates) {
    std::printf("%s:", key);
    const std::size_t count = (std::min)(candidates.size(), static_cast<std::size_t>(10));
    for (std::size_t i = 0; i < count; ++i) {
        std::printf(" %s", candidates[i].text.c_str());
    }
    std::printf("\n");
}

} // namespace

int main() {
    const std::wstring path = defaultDictPath();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "FAIL: open dict.bin\n");
        return 1;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        std::fprintf(stderr, "FAIL: map dict.bin\n");
        return 1;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        std::fprintf(stderr, "FAIL: view dict.bin\n");
        CloseHandle(mapping);
        return 1;
    }

    BinaryDictReader reader;
    if (!reader.attach(view)) {
        std::fprintf(stderr, "FAIL: attach dict.bin\n");
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        return 1;
    }

    const auto nijintian = Decode(reader, "nijintian");
    const auto xian = Decode(reader, "xian");
    const auto shangwu = Decode(reader, "shangwu");
    const auto shangwut = DecodeWithInputCompletions(reader, "shangwut");
    PrintFirst("nijintian", nijintian);
    PrintFirst("xian", xian);
    PrintFirst("shangwu", shangwu);
    PrintFirst("shangwut", shangwut);

    bool ok = true;
    auto require = [&ok](bool condition, const char* message) {
        if (!condition) {
            std::fprintf(stderr, "FAIL: %s\n", message);
            ok = false;
        }
    };

    require(Contains(nijintian, "你今天", CandidateType::FullSentence, 9, 3),
            "missing full 你今天");
    require(Contains(nijintian, "你", CandidateType::Prefix, 2, 1),
            "missing prefix 你");
    require(Contains(nijintian, "你进", CandidateType::Prefix, 5, 2),
            "missing prefix 你进");
    require(Contains(nijintian, "你今", CandidateType::Prefix, 5, 2),
            "missing prefix 你今");
    require(Contains(nijintian, "你近", CandidateType::Prefix, 5, 2),
            "missing prefix 你近");

    require(Contains(xian, "先", CandidateType::FullSentence, 4, 1),
            "missing 先 on xian path");
    require(Contains(xian, "现", CandidateType::FullSentence, 4, 1),
            "missing 现 on xian path");
    require(Contains(xian, "线", CandidateType::FullSentence, 4, 1),
            "missing 线 on xian path");
    require(Contains(xian, "西安", CandidateType::FullSentence, 4, 2),
            "missing 西安 on xi+an path");

    const char* const expectedShangwuWords[] = {
        "上午", "商务", "尚无", "尚武", "晌午"
    };
    for (std::size_t i = 0; i < std::size(expectedShangwuWords); ++i) {
        const std::size_t index = IndexOf(shangwu, expectedShangwuWords[i]);
        require(index == i, "shangwu exact full words must lead the candidate list");
        const CandidateMeta* candidate = FindCandidate(shangwu, expectedShangwuWords[i]);
        require(candidate != nullptr, "missing shangwu exact full word");
        if (candidate) {
            require(candidate->type == CandidateType::FullSentence,
                    "shangwu exact word must be a full sentence candidate");
            require(candidate->score.token_count == 1,
                    "shangwu exact word must be a single dictionary token");
            require(candidate->consumed_raw.end == 7,
                    "shangwu exact word must consume the full raw input");
            require(candidate->consumed_syllable.end == 2,
                    "shangwu exact word must consume both syllables");
        }
    }
    const std::size_t shangPrefixIndex = IndexOf(shangwu, "上");
    require(shangPrefixIndex < shangwu.size(), "missing shang prefix for shangwu");
    for (const char* word : expectedShangwuWords) {
        require(IndexOf(shangwu, word) < shangPrefixIndex,
                "shangwu exact full words must precede partial prefixes");
    }

    require(IndexOf(nijintian, "你今天") < IndexOf(nijintian, "你"),
            "nijintian full sentence must still lead its prefix");
    require(IndexOf(nijintian, "你") < IndexOf(nijintian, "你进"),
            "nijintian prefix ordering regressed");
    require(IndexOf(xian, "先") < IndexOf(xian, "西安") &&
            IndexOf(xian, "西安") < IndexOf(xian, "现"),
            "xian boundary ordering regressed");
    require(IndexOf(shangwut, "商务谈判") < IndexOf(shangwut, "商务"),
            "whole-word completion must precede a shorter prefix");

    InputSession session;
    session.replaceRawInputForTest("nijintian", 9);
    const CandidateMeta* nijin = FindCandidate(nijintian, "你进");
    require(nijin != nullptr, "missing 你进 for partial commit plan");
    if (nijin) {
        const auto plan = CompositionController::Prepare(
            session, "nijintian", *nijin, nijintian);
        require(plan.has_value(), "partial commit plan missing");
        if (plan) {
            require(plan->partial, "你进 should be partial");
            require(plan->learning_key == "nijin", "partial learning key should be nijin");
            require(CompositionController::Apply(session, *plan),
                    "partial commit apply failed");
            require(session.rawInput() == "tian", "partial commit should retain tian");
            require(session.contextState().confirmed_text == "你进",
                    "confirmed context should be 你进");

            const auto tian = Decode(reader, "tian", &session.contextState());
            const std::size_t tianIndex = IndexOf(tian, "天");
            const std::size_t sweetIndex = IndexOf(tian, "甜");
            require(tianIndex < sweetIndex, "context should rank 天 before 甜");

            require(session.backspace(), "backspace after partial commit failed");
            require(session.rawInput() == "tia", "backspace should edit pending input");
            require(session.contextState().confirmed_text == "你进",
                    "backspace should preserve confirmed context");
        }
    }

    InputSession xianSession;
    xianSession.replaceRawInputForTest("xian", 4);
    const CandidateMeta* xianCandidate = FindCandidate(xian, "西安");
    require(xianCandidate != nullptr, "missing 西安 for full commit");
    if (xianCandidate) {
        const auto plan = CompositionController::Prepare(
            xianSession, "xian", *xianCandidate, xian);
        require(plan.has_value() && !plan->partial, "西安 should be a full commit");
        if (plan) {
            require(CompositionController::Apply(xianSession, *plan),
                    "西安 full commit failed");
            require(!xianSession.hasInput(), "full commit should clear pending input");
            xianSession.replaceRawInputForTest("shi", 3);
            const auto shi = Decode(reader, "shi");
            require(!shi.empty(), "new input after full commit should decode normally");
        }
    }

    IncrementalDecoder progressiveDecoder;
    const std::string progressive = "yinyongdedaima";
    for (std::size_t length = 1; length <= progressive.size(); ++length) {
        const std::string key = progressive.substr(0, length);
        const auto candidates = DecodeIncremental(progressiveDecoder, reader, key);
        IncrementalDecoder coldDecoder;
        const auto coldCandidates = DecodeIncremental(coldDecoder, reader, key);
        require(candidates.size() == coldCandidates.size(),
                "progressive decode size differs from cold decode");
        if (candidates.size() == coldCandidates.size()) {
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                require(candidates[i].text == coldCandidates[i].text &&
                        candidates[i].stable_id == coldCandidates[i].stable_id,
                        "progressive decode differs from cold decode");
            }
        }
        if (key.size() >= 7) {
            require(!candidates.empty(), "progressive input lost every candidate");
            if (!candidates.empty()) {
                if (candidates.front().text.rfind("引用", 0) != 0) {
                    std::fprintf(stderr, "  key=%s first=%s tokens=%d\n",
                                 key.c_str(), candidates.front().text.c_str(),
                                 candidates.front().score.token_count);
                }
                require(candidates.front().text.rfind("引用", 0) == 0,
                        "progressive input lost the already-leading 引用 path");
                require(candidates.front().text.rfind("因用", 0) != 0,
                        "progressive input regressed to character concatenation");
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(mapping);
    if (!ok) return 1;
    std::printf("All real-dictionary prefix candidate tests passed\n");
    return 0;
}

