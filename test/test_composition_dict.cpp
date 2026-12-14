// test/test_composition_dict.cpp — Real-dictionary commit/backspace integration.
//
// Candidate generation and ordering have one shared regression suite in
// test_candidate_policy.cpp. This file intentionally tests a separate concern:
// once a real candidate is selected, CompositionController must consume the
// right raw span, preserve an unfinished suffix, and keep confirmed context.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "../dll/candidate_assembler.h"
#include "../dll/composition_controller.h"
#include "../dll/input_session.h"
#include "../dll/lattice_decoder.h"
#include "../dll/syllable_graph.h"
#include "../shared/dict_binary.h"
#include "test_common.h"

namespace {

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

const CandidateMeta* FindCandidate(const std::vector<CandidateMeta>& candidates,
                                   const char* text) {
    for (const auto& candidate : candidates) {
        if (candidate.text == text) return &candidate;
    }
    return nullptr;
}

std::vector<LexiconEntry> LookupExact(const BinaryDictReader& reader,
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

std::vector<CandidateMeta> Decode(const BinaryDictReader& reader,
                                  const std::string& key) {
    const SyllableGraph graph = SyllableGraph::Build(key, key.size(), {}, true);
    LatticeResult lattice = LatticeDecoder::Decode(
        graph, 24, 64,
        [&reader](const std::string& lookup) {
            return LookupExact(reader, lookup);
        });
    return CandidateAssembler::Assemble(std::move(lattice), {}, 24, 16, 48);
}

}  // namespace

int main() {
    const std::wstring path = defaultDictPath();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return Fail("open dict.bin") ? 0 : 1;
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) return Fail("map dict.bin") ? 0 : 1;
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(mapping);
        return Fail("view dict.bin") ? 0 : 1;
    }

    BinaryDictReader reader;
    if (!reader.attach(view)) {
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        return Fail("attach dict.bin") ? 0 : 1;
    }

    const auto nijintian = Decode(reader, "nijintian");
    const auto xian = Decode(reader, "xian");
    bool ok = true;

    // Selecting 你进 must learn only nijin and leave tian pending. The old
    // implementation learned the whole nijintian key and then cleared the tail.
    InputSession partialSession;
    partialSession.replaceRawInputForTest("nijintian", 9);
    const CandidateMeta* nijin = FindCandidate(nijintian, "你进");
    if (!nijin) {
        ok = Fail("missing 你进 for partial commit plan");
    } else {
        const auto plan = CompositionController::Prepare(
            partialSession, "nijintian", *nijin, nijintian);
        if (!plan) {
            ok = Fail("partial commit plan missing");
        } else {
            ok = plan->partial && plan->learning_key == "nijin" && ok;
            if (plan->learning_key != "nijin") Fail("partial learning key should be nijin");
            if (!CompositionController::Apply(partialSession, *plan)) {
                ok = Fail("partial commit apply failed");
            }
            if (partialSession.rawInput() != "tian") {
                ok = Fail("partial commit did not preserve pending tian") && ok;
            }
            if (partialSession.contextState().confirmed_text != "你进") {
                ok = Fail("partial commit did not retain confirmed context") && ok;
            }
            if (!partialSession.backspace()) {
                ok = Fail("backspace after partial commit failed");
            }
            if (partialSession.rawInput() != "tia") {
                ok = Fail("backspace did not edit the pending suffix");
            }
            if (partialSession.contextState().confirmed_text != "你进") {
                ok = Fail("backspace removed confirmed context");
            }
        }
    }

    // xi+an must remain a full commit: it consumes all raw input and clears the
    // composition so the next pinyin query starts from an empty session.
    InputSession fullSession;
    fullSession.replaceRawInputForTest("xian", 4);
    const CandidateMeta* xianCandidate = FindCandidate(xian, "西安");
    if (!xianCandidate) {
        ok = Fail("missing 西安 for full commit") && ok;
    } else {
        const auto plan = CompositionController::Prepare(
            fullSession, "xian", *xianCandidate, xian);
        if (!plan || plan->partial) {
            ok = Fail("西安 should be a full commit") && ok;
        } else if (!CompositionController::Apply(fullSession, *plan)) {
            ok = Fail("西安 full commit failed") && ok;
        } else {
            if (fullSession.hasInput()) Fail("full commit should clear pending input");
            fullSession.replaceRawInputForTest("shi", 3);
            if (Decode(reader, "shi").empty()) {
                ok = Fail("new input after full commit should decode normally") && ok;
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(mapping);
    if (!ok) return 1;
    std::printf("All real-dictionary composition tests passed\n");
    return 0;
}