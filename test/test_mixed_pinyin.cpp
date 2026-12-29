// test/test_mixed_pinyin.cpp — T3 DLL mixed-query scheduling/gating regression.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../dll/candidate_meta.h"
#include "../dll/composition_controller.h"
#include "../dll/dict_client.h"
#include "../dll/legacy_evidence.h"
#include "../dll/mixed_pinyin_types.h"
#include "../dll/learned_mixed_recall.h"
#include "../dll/pinyin_engine.h"
#include "../shared/ipc_protocol.h"
#include "../shared/pinyin_typo_map.h"
#include "../shared/mixed_input.h"
#include "../shared/unique_handle.h"
#include "test_common.h"

namespace {

using pinyin_learned_recall::LearnedMixedMatch;
using pinyin_learned_recall::MatchLearnedMixedKey;

int g_failures = 0;

void LOG(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::fflush(stdout);
}

bool Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

int64_t NowMicroseconds() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring result(path, length);
    const size_t slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    result.resize(slash + 1);
    return result;
}

bool EnsureDirectory(const std::wstring& path) {
    return CreateDirectoryW(path.c_str(), nullptr) ||
           GetLastError() == ERROR_ALREADY_EXISTS;
}

bool WriteUtf8(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                              &written, nullptr);
    CloseHandle(file);
    return ok && written == text.size();
}

void DeleteDirectoryFiles(const std::wstring& directory) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = directory + L"\\" + data.cFileName;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirectoryFiles(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory.c_str());
}

DWORD RunCompilerProcess(const std::wstring& compiler,
                         const std::wstring& inputDir,
                         const std::wstring& outputFile) {
    const std::wstring command = L"\"" + compiler + L"\" \"" + inputDir +
        L"\" \"" + outputFile + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return 1;
    }
    CloseHandle(pi.hThread);
    const DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 ? exitCode : 124;
}

std::string M4TestWord(int index) {
    static const char* kChars[] = {"甲", "乙", "丙", "丁", "戊", "己", "庚", "辛", "壬"};
    return std::string(kChars[(index / 9) % 9]) + kChars[index % 9];
}

bool WriteFixture(const std::wstring& inputDir, int variant,
                  bool includeM4 = false, bool includeTypoWords = false) {
    const std::string header =
        "---\nname: test\nversion: test\nsort: by_weight\n...\n";
    const std::string charMain = header +
        "先\txian\t1000\n你\tni\t1000\n我\two\t1000\n不\tbu\t1000\n知\tzhi\t1000\n"
        "道\tdao\t1000\n想\txiang\t1000\n吃\tchi\t1000\n面\tmian\t1000\n"
        "天\ttian\t1000\n下\txia\t1000\n雨\tyu\t1000\n老\tlao\t1000\n"
        "王\twang\t1000\n为\twei\t1000\n什\tshen\t1000\n么\tme\t1000\n"
        "喜\txi\t1000\n欢\thuan\t1000\n来\tlai\t1000\n昨\tzuo\t1000\n"
        "每\tmei\t1000\n色\tse\t1000\n";
    std::string charMainWithTypo = charMain;
    if (includeTypoWords) {
        charMainWithTypo += "长\tchang\t1000\n成\tcheng\t900\n重\tchong\t800\n";
    }
    const std::string charExtra = header + "安\tan\t1000\n";
    std::string base = header +
        "方案\tfang an\t1000\n"
        "反感\tfan gan\t900\n"
        "西安\txi an\t800\n" +
        std::string("现在\txian zai\t") + std::to_string(700 + variant) + "\n" +
        "明天\tming tian\t600\n"
        "每天\tmei tian\t550\n"
        "没有\tmei you\t500\n"
        "你好\tni hao\t1000\n"
        "知道\tzhi dao\t900\n"
        "昨天\tzuo tian\t800\n"
        "下雨\txia yu\t800\n"
        "老王\tlao wang\t800\n"
        "为什么\twei shen me\t800\n"
        "喜欢\txi huan\t800\n";
    if (includeTypoWords) {
        base += "长\tchang\t1000\n成\tcheng\t900\n重\tchong\t800\n";
    }
    if (includeM4) {
        for (int i = 0; i < 49; ++i) {
            const int frequency = (i == 48) ? 1 : 100;
            base += M4TestWord(i) + "\txian zai\t" +
                    std::to_string(frequency) + "\n";
        }
    }
    const std::string ext = header + "额外\te wai\t1000\n";
    const std::string others = header + "其他\tqi ta\t1000\n";
    const std::string tencent = header + "天安门\ttian an men\t1000\n";
    return WriteUtf8(inputDir + L"\\8105.dict.yaml", charMainWithTypo) &&
           WriteUtf8(inputDir + L"\\41448.dict.yaml", charExtra) &&
           WriteUtf8(inputDir + L"\\base.dict.yaml", base) &&
           WriteUtf8(inputDir + L"\\ext.dict.yaml", ext) &&
           WriteUtf8(inputDir + L"\\others.dict.yaml", others) &&
           WriteUtf8(inputDir + L"\\tencent.dict.yaml", tencent);
}

bool BuildFixture(const std::wstring& root, int variant,
                  std::wstring* dictDir, uint64_t* fingerprint,
                  bool includeM4 = false, bool includeTypoWords = false) {
    const std::wstring inputDir = root + L"\\input";
    const std::wstring outputDir = root + L"\\output";
    if (!EnsureDirectory(root) || !EnsureDirectory(inputDir) ||
        !EnsureDirectory(outputDir) ||
        !WriteFixture(inputDir, variant, includeM4, includeTypoWords)) {
        return false;
    }
    const std::wstring dictPath = outputDir + L"\\dict.bin";
    if (RunCompilerProcess(ExecutableDirectory() + L"dict_compiler.exe",
                           inputDir, dictPath) != 0) {
        return false;
    }
    if (dictDir) *dictDir = outputDir;
    if (fingerprint) {
        HANDLE file = CreateFileW(dictPath.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
            CloseHandle(file);
            return false;
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                                 &read, nullptr);
        CloseHandle(file);
        if (!ok || read != bytes.size()) return false;
        uint64_t hash = 14695981039346656037ull;
        for (uint8_t byte : bytes) {
            hash ^= byte;
            hash *= 1099511628211ull;
        }
        *fingerprint = hash;
    }
    return true;
}
struct ServiceProcess {
    PROCESS_INFORMATION info = {};
    bool running = false;

    ~ServiceProcess() { Stop(); }

    bool Start(const std::wstring& dictPath, uint32_t mixedDelayMs = 0,
               bool corruptMixed = false) {
        HANDLE stale = OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_SERVICE_READY);
        if (stale) {
            ResetEvent(stale);
            CloseHandle(stale);
        }
        const std::wstring service = ExecutableDirectory() + L"test_service.exe";
        std::wstring command = L"\"" + service + L"\" \"" + dictPath + L"\"";
        if (mixedDelayMs > 0 || corruptMixed) {
            command += L" " + std::to_wstring(mixedDelayMs);
            if (corruptMixed) command += L" 1";
        }
        std::vector<wchar_t> buffer(command.begin(), command.end());
        buffer.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
        si.wShowWindow = SW_HIDE;
        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        si.hStdInput = nul;
        si.hStdOutput = nul;
        si.hStdError = nul;
        const BOOL created = CreateProcessW(nullptr, buffer.data(), nullptr, nullptr,
            TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &info);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!created) return false;
        running = true;
        CloseHandle(info.hThread);
        info.hThread = nullptr;
        for (int i = 0; i < 100; ++i) {
            if (WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
                running = false;
                return false;
            }
            HANDLE ready = OpenEventW(SYNCHRONIZE, FALSE, TEST_SERVICE_READY);
            if (ready) {
                const DWORD wait = WaitForSingleObject(ready, 0);
                CloseHandle(ready);
                if (wait == WAIT_OBJECT_0) return true;
            }
            Sleep(50);
        }
        Stop();
        return false;
    }

    void Stop() {
        if (!info.hProcess) return;
        HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_IPC_EVT_STOP);
        if (stop) {
            SetEvent(stop);
            CloseHandle(stop);
        }
        if (WaitForSingleObject(info.hProcess, 3000) != WAIT_OBJECT_0) {
            TerminateProcess(info.hProcess, 124);
            WaitForSingleObject(info.hProcess, 1000);
        }
        CloseHandle(info.hProcess);
        info.hProcess = nullptr;
        running = false;
        Sleep(50);
    }
};

IpcEndpoint TestEndpoint() {
    IpcEndpoint endpoint;
    endpoint.mapping = TEST_IPC_MAPPING;
    endpoint.query_event = TEST_IPC_EVT_QUERY;
    endpoint.reply_event = TEST_IPC_EVT_REPLY;
    endpoint.mutex = TEST_IPC_MUTEX;
    endpoint.fallback_mapping = TEST_IPC_MAPPING;
    endpoint.fallback_query_event = TEST_IPC_EVT_QUERY;
    endpoint.fallback_reply_event = TEST_IPC_EVT_REPLY;
    endpoint.fallback_mutex = TEST_IPC_MUTEX;
    endpoint.ready_event = TEST_SERVICE_READY;
    endpoint.fallback_ready_event = TEST_SERVICE_READY;
    return endpoint;
}

std::unique_ptr<PinyinEngine> MakeEngine(PinyinSettings* settings,
                                         bool enabled) {
    auto engine = std::make_unique<PinyinEngine>();
    engine->m_dict = DictClient(TestEndpoint());
    engine->m_dict.init();
    engine->setSettings(settings);
    engine->m_mixedPinyinSchedulingEnabled = enabled;
    return engine;
}

void TypeInput(PinyinEngine* engine, const std::string& input) {
    engine->session().replaceRawInputForTest(input, input.size());
    engine->updateCandidates();
}

bool SameDouble(double left, double right) {
    return left == right;
}

bool SameLegacyCandidateCore(const CandidateMeta& left,
                             const CandidateMeta& right) {
    return left.text == right.text &&
           left.type == right.type &&
           left.consumed_raw.begin == right.consumed_raw.begin &&
           left.consumed_raw.end == right.consumed_raw.end &&
           left.consumed_raw.valid == right.consumed_raw.valid &&
           left.consumed_syllable.begin == right.consumed_syllable.begin &&
           left.consumed_syllable.end == right.consumed_syllable.end &&
           left.consumed_syllable.valid == right.consumed_syllable.valid &&
           left.score.system_frequency == right.score.system_frequency &&
           left.score.user_frequency == right.score.user_frequency &&
           SameDouble(left.score.system_frequency_score, right.score.system_frequency_score) &&
           SameDouble(left.score.user_frequency_score, right.score.user_frequency_score) &&
           SameDouble(left.score.path_score, right.score.path_score) &&
           SameDouble(left.score.context_score, right.score.context_score) &&
           SameDouble(left.score.total_score, right.score.total_score) &&
           left.score.token_count == right.score.token_count &&
           left.score.completion_character_count == right.score.completion_character_count &&
           left.score.predictive_completion == right.score.predictive_completion &&
           left.score.direct_dictionary_completion == right.score.direct_dictionary_completion &&
           left.score.continuation_exact == right.score.continuation_exact &&
           left.source == right.source &&
           left.stable_id == right.stable_id &&
           left.suppress_learning == right.suppress_learning;
}

bool SameCandidate(const CandidateMeta& left, const CandidateMeta& right) {
    return SameLegacyCandidateCore(left, right) &&
           left.canonical_key == right.canonical_key &&
           left.canonical_syllables == right.canonical_syllables &&
           left.match_kind == right.match_kind &&
           left.search_status == right.search_status &&
           left.search_flags == right.search_flags &&
           left.initial_count == right.initial_count;
}

bool SameCandidates(const std::vector<CandidateMeta>& left,
                    const std::vector<CandidateMeta>& right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        if (!SameCandidate(left[i], right[i])) return false;
    }
    return true;
}

bool SameLegacyCandidates(const std::vector<CandidateMeta>& left,
                          const std::vector<CandidateMeta>& right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        if (!SameLegacyCandidateCore(left[i], right[i])) return false;
    }
    return true;
}

std::vector<CandidateMeta> LegacyCandidatesOnly(
    const std::vector<CandidateMeta>& candidates) {
    std::vector<CandidateMeta> result;
    for (const auto& candidate : candidates) {
        if (candidate.source == CandidateSource::Legacy) result.push_back(candidate);
    }
    return result;
}

size_t CountText(const std::vector<CandidateMeta>& candidates,
                 const std::string& text) {
    return static_cast<size_t>(std::count_if(candidates.begin(), candidates.end(),
        [&](const CandidateMeta& candidate) { return candidate.text == text; }));
}

size_t IndexOfText(const std::vector<CandidateMeta>& candidates,
                   const std::string& text,
                   CandidateSource source = CandidateSource::Legacy) {
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].text == text && candidates[i].source == source) {
            return i;
        }
    }
    return candidates.size();
}

const MixedPinyinCandidate* FindMixedCandidate(
    const MixedPinyinSnapshot& snapshot,
    const std::string& word,
    const std::string& syllables,
    uint16_t rawEnd) {
    for (const auto& candidate : snapshot.reply.candidates) {
        if (candidate.word == word &&
            candidate.canonical_syllables == syllables &&
            candidate.raw_begin == 0 &&
            candidate.raw_end == rawEnd) {
            return &candidate;
        }
    }
    return nullptr;
}

const char* TransportName(MixedQueryTransport transport) {
    switch (transport) {
        case MixedQueryTransport::Ok: return "Ok";
        case MixedQueryTransport::Unsupported: return "Unsupported";
        case MixedQueryTransport::NotProbed: return "NotProbed";
        case MixedQueryTransport::Disabled: return "Disabled";
        case MixedQueryTransport::LocalDeferred: return "LocalDeferred";
        case MixedQueryTransport::InvalidInput: return "InvalidInput";
        case MixedQueryTransport::Timeout: return "Timeout";
        case MixedQueryTransport::Busy: return "Busy";
        case MixedQueryTransport::Disconnected: return "Disconnected";
        case MixedQueryTransport::ProtocolError: return "ProtocolError";
        case MixedQueryTransport::Failed: return "Failed";
        default: return "Unknown";
    }
}
void TestEvidenceClassifierUnit() {
    LegacyEvidence exactFull = ClassifyLegacyEvidence({
        true, false, true, false, true, false, false, false, false,
        7, 7, 0
    });
    Expect(exactFull.kind == LegacyEvidenceKind::ExactFullPinyin,
           "xianzai/xian classify as ExactFullPinyin");
    Expect(!ShouldQueryMixedPinyin(exactFull, true, true, false, false, true),
           "ExactFullPinyin blocks mixed query");

    LegacyEvidence abbrev = ClassifyLegacyEvidence({
        false, true, false, true, false, false, false, false, false,
        2, 0, 0
    });
    Expect(abbrev.kind == LegacyEvidenceKind::ExactAbbrev,
           "xz classifies as ExactAbbrev");
    Expect(!ShouldQueryMixedPinyin(abbrev, true, true, false, false, true),
           "ExactAbbrev blocks mixed query");

    LegacyEvidence incomplete = ClassifyLegacyEvidence({
        false, true, false, false, true, false, false, false, false,
        5, 0, 4
    });
    Expect(incomplete.kind == LegacyEvidenceKind::IncompleteTail,
           "xianz/mingt/meiy classify as IncompleteTail");
    Expect(ShouldQueryMixedPinyin(incomplete, true, true, false, false, true),
           "IncompleteTail allows mixed query");

    LegacyEvidence prefix = ClassifyLegacyEvidence({
        true, false, false, false, true, false, false, false, false,
        5, 0, 5
    });
    Expect(prefix.kind == LegacyEvidenceKind::PrefixCompletion,
           "complete prefix-only key classifies as PrefixCompletion");
    Expect(ShouldQueryMixedPinyin(prefix, true, true, false, false, true),
           "PrefixCompletion allows mixed query");

    LegacyEvidence coherent = ClassifyLegacyEvidence({
        true, false, false, false, false, true, false, false, false,
        10, 10, 0
    });
    Expect(coherent.kind == LegacyEvidenceKind::CoherentComposition,
           "coherent lattice sentence is classified");
    Expect(ShouldQueryMixedPinyin(coherent, true, true, false, false, true),
           "CoherentComposition allows mixed correction while legacy candidates remain");

    LegacyEvidence speculative = ClassifyLegacyEvidence({
        false, false, false, false, false, false, true, false, false,
        4, 0, 0
    });
    Expect(speculative.kind == LegacyEvidenceKind::SpeculativeCompose,
           "xzai style speculative compose is classified");
    Expect(ShouldQueryMixedPinyin(speculative, true, true, false, false, true),
           "SpeculativeCompose allows mixed query");

    LegacyEvidence dpOnly = ClassifyLegacyEvidence({
        false, true, false, false, false, false, false, true, true,
        5, 0, 0
    });
    Expect(dpOnly.kind == LegacyEvidenceKind::None && dpOnly.has_dp_fallback,
           "DP/fuzzy-only fallback remains None evidence");
    Expect(ShouldQueryMixedPinyin(dpOnly, true, true, false, false, true),
           "DP/fuzzy fallback does not block mixed query");

    Expect(!ShouldQueryMixedPinyin(incomplete, false, true, false, false, true),
           "scheduling switch can disable mixed query");
    Expect(!ShouldQueryMixedPinyin(incomplete, true, false, false, false, true),
           "double-pinyin mode blocks mixed query");
    Expect(!ShouldQueryMixedPinyin(incomplete, true, true, true, false, true),
           "V mode blocks mixed query");
    Expect(!ShouldQueryMixedPinyin(incomplete, true, true, false, true, true),
           "empty raw input blocks mixed query");
    Expect(!ShouldQueryMixedPinyin(incomplete, true, true, false, false, false),
           "unhealthy legacy transport blocks mixed query");
}

void TestInputAndRequestIdentityUnit() {
    MixedInput parsed;
    Expect(ParseMixedInput("XIAN'z", &parsed) &&
           parsed.raw == "xianz" &&
           parsed.encoded == "xian'z" &&
           parsed.boundaries.size() == 1 && parsed.boundaries[0] == 4,
           "ParseMixedInput normalizes case and preserves explicit boundary");
    Expect(!ParseMixedInput("xian1", &parsed),
           "ParseMixedInput rejects non-letter input");
    Expect(!ParseMixedInput("''", &parsed),
           "ParseMixedInput rejects empty apostrophe-only input");

    MixedPinyinReply reply;
    reply.transport = MixedQueryTransport::Ok;
    reply.status = MixedSearchStatus::Complete;
    Expect(reply.HasUsableSearch() && reply.IsCacheable(),
           "Complete mixed reply is usable and cacheable");
    reply.status = MixedSearchStatus::Partial;
    reply.flags = IPC_MIXED_REPLY_DEADLINE_HIT;
    Expect(reply.HasUsableSearch() && reply.IsCacheable(),
           "Partial mixed reply is explicit and cacheable with its status");
    reply.status = MixedSearchStatus::Deferred;
    reply.flags = IPC_MIXED_REPLY_DEFERRED;
    Expect(reply.HasUsableSearch() && !reply.IsCacheable(),
           "Deferred mixed reply is temporary and must not be cached as complete");
    reply.status = MixedSearchStatus::Unsupported;
    Expect(!reply.HasUsableSearch() && !reply.IsCacheable(),
           "Unsupported mixed reply is not usable/cacheable");

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    auto engine = std::make_unique<PinyinEngine>();
    engine->m_dict = DictClient(TestEndpoint());
    engine->setSettings(&settings);
    engine->session().replaceRawInputForTest("xzai", 4);
    engine->m_lookupKey = "xzai";

    MixedQueryRequestContext request;
    request.raw_input = engine->session().rawInput();
    request.encoded_input = engine->session().encodeWithExplicitBoundaries();
    request.lookup_key = engine->m_lookupKey;
    request.session_generation = engine->session().generation();
    request.commit_generation = engine->session().commitGeneration();
    request.dict_data_epoch = engine->m_dict.dataEpoch();
    request.input_mode = static_cast<uint32_t>(settings.inputMode);
    request.double_pinyin_scheme =
        static_cast<uint32_t>(settings.doublePinyinScheme);
    request.valid = true;
    Expect(engine->isMixedRequestCurrent(request),
           "captured mixed request matches current session/gen/key/epoch");
    engine->session().replaceRawInputForTest("mtian", 5);
    Expect(!engine->isMixedRequestCurrent(request),
           "raw-input replacement invalidates an older mixed request");
    engine->session().replaceRawInputForTest("xzai", 4);
    request.session_generation += 1;
    Expect(!engine->isMixedRequestCurrent(request),
           "stale session generation is rejected even with same raw text");

    {
        MixedPinyinReply partialReply;
        partialReply.transport = MixedQueryTransport::Ok;
        partialReply.status = MixedSearchStatus::Partial;
        partialReply.flags = IPC_MIXED_REPLY_DEADLINE_HIT;
        MixedPinyinCandidate partialCandidate;
        partialCandidate.word = "现在";
        partialCandidate.canonical_key = "xianzai";
        partialCandidate.canonical_syllables = "xian+zai";
        partialCandidate.raw_end = 4;
        partialCandidate.syllable_count = 2;
        partialCandidate.token_count = 1;
        partialCandidate.kind = static_cast<uint8_t>(MixedCandidateKind::FullDictionaryWord);
        partialReply.candidates.push_back(partialCandidate);

        engine->clearMixedCache();
        engine->storeCachedMixed("partial-cache-key", partialReply);
        MixedPinyinReply restored;
        Expect(engine->mixedCacheSize() == 1 &&
               engine->restoreCachedMixed("partial-cache-key", &restored) &&
               restored.status == MixedSearchStatus::Partial &&
               restored.flags == IPC_MIXED_REPLY_DEADLINE_HIT,
               "Partial mixed reply is cached without losing status/flags");

        MixedPinyinReply deferredReply;
        deferredReply.transport = MixedQueryTransport::Ok;
        deferredReply.status = MixedSearchStatus::Deferred;
        deferredReply.flags = IPC_MIXED_REPLY_DEFERRED;
        engine->storeCachedMixed("deferred-cache-key", deferredReply);
        Expect(engine->mixedCacheSize() == 1,
               "Deferred mixed reply is not inserted into mixed cache");

        engine->m_lastMixedSnapshot = MixedPinyinSnapshot{};
        engine->m_lastMixedSnapshot.valid = true;
        engine->m_lastMixedSnapshot.reply = partialReply;
        const auto built = engine->BuildMixedCandidates(4, "");
        Expect(built.size() == 1 &&
               built[0].search_status == CandidateSearchStatus::Partial,
               "Partial mixed candidate retains partial search status");
    }

    {
        engine->clearCandidateCache();
        const std::size_t limit = engine->legacyEvidenceCacheMaxEntries();
        Expect(limit == 256, "legacy evidence cache has explicit 256-entry cap");
        LegacyEvidence evidence;
        const std::size_t total = limit + 37;
        for (std::size_t i = 0; i < total; ++i) {
            evidence.raw_length = i + 1;
            engine->storeCachedLegacyEvidence(
                "stress-" + std::to_string(i), evidence);
        }
        Expect(engine->legacyEvidenceCacheSize() == limit &&
               engine->legacyEvidenceCacheEvictions() == 37,
               "legacy evidence cache evicts oldest entries at capacity");
        LegacyEvidence restored;
        Expect(engine->restoreCachedLegacyEvidence("stress-37", &restored),
               "recent legacy evidence survives capacity eviction");
        const uint64_t evictionsBeforeHot = engine->legacyEvidenceCacheEvictions();
        for (int i = 0; i < 1000; ++i) {
            evidence.raw_length = static_cast<std::size_t>(i);
            engine->storeCachedLegacyEvidence("stress-37", evidence);
        }
        Expect(engine->legacyEvidenceCacheSize() == limit &&
               engine->legacyEvidenceCacheEvictions() == evictionsBeforeHot,
               "high-frequency repeated key updates do not evict");
        engine->storeCachedLegacyEvidence("stress-extra", evidence);
        Expect(engine->restoreCachedLegacyEvidence("stress-37", &restored) &&
               !engine->restoreCachedLegacyEvidence("stress-38", &restored),
               "recency touch protects hot key and evicts the next oldest");
        const std::size_t approxBytes = engine->legacyEvidenceCacheApproxBytes();
        LOG("M2_LEGACY_EVIDENCE\tlimit=%zu\tsize=%zu\tevictions=%llu\tapprox_bytes=%zu\n",
            limit, engine->legacyEvidenceCacheSize(),
            static_cast<unsigned long long>(engine->legacyEvidenceCacheEvictions()),
            approxBytes);
        Expect(approxBytes > 0 && engine->legacyEvidenceCacheSize() <= limit,
               "bounded legacy evidence cache reports bounded memory");
    }
}

CandidateMeta MakeTestLegacyCandidate(
    const std::string& text,
    size_t raw_end,
    size_t syllable_count,
    int token_count,
    double score,
    bool predictive = false,
    bool direct = false) {
    CandidateMeta candidate;
    candidate.text = text;
    candidate.type = CandidateType::FullSentence;
    candidate.consumed_raw = {0, raw_end, raw_end > 0};
    candidate.consumed_syllable = {0, syllable_count, syllable_count > 0};
    candidate.score.path_score = score;
    candidate.score.total_score = score;
    candidate.score.token_count = token_count;
    candidate.score.predictive_completion = predictive;
    candidate.score.direct_dictionary_completion = direct;
    candidate.stable_id = MakeStableCandidateId(
        candidate.type, candidate.text, candidate.consumed_raw,
        candidate.consumed_syllable);
    return candidate;
}

CandidateMeta MakeTestMixedCandidate(
    const std::string& text,
    size_t raw_end,
    size_t syllable_count,
    int token_count,
    int frequency,
    int user_frequency = 0,
    CandidateMatchKind kind = CandidateMatchKind::MixedDictionaryWord,
    CandidateSearchStatus status = CandidateSearchStatus::Complete,
    uint32_t flags = 0) {
    MixedCandidateInput input;
    input.text = text;
    input.canonical_key = "canonical";
    input.canonical_syllables = "canon+ical";
    input.system_frequency = frequency;
    input.user_frequency = user_frequency;
    input.raw_begin = 0;
    input.raw_end = raw_end;
    input.syllable_count = syllable_count;
    input.token_count = token_count;
    input.initial_count = 1;
    input.match_kind = kind;
    input.search_status = status;
    input.search_flags = flags;
    return CandidateAssembler::MakeMixedCandidate(input);
}

void TestMixedCandidateAssemblerUnit() {
    {
        MixedCandidateInput input;
        input.text = "现在";
        input.canonical_key = "xianzai";
        input.canonical_syllables = "xian+zai";
        input.system_frequency = 777;
        input.user_frequency = 55;
        input.raw_begin = 0;
        input.raw_end = 5;
        input.syllable_count = 2;
        input.token_count = 1;
        input.initial_count = 1;
        input.match_kind = CandidateMatchKind::MixedDictionaryWord;
        input.search_status = CandidateSearchStatus::Partial;
        input.search_flags = IPC_MIXED_REPLY_BEAM_PRUNED;
        input.continuation_match = true;
        input.continuation_exact = true;
        const CandidateMeta candidate =
            CandidateAssembler::MakeMixedCandidate(input);
        Expect(candidate.text == input.text &&
               candidate.canonical_key == input.canonical_key &&
               candidate.canonical_syllables == input.canonical_syllables &&
               candidate.source == CandidateSource::Mixed &&
               candidate.match_kind == CandidateMatchKind::MixedDictionaryWord &&
               candidate.type == CandidateType::FullSentence &&
               candidate.consumed_raw.begin == 0 &&
               candidate.consumed_raw.end == 5 &&
               candidate.consumed_raw.valid &&
               candidate.consumed_syllable.begin == 0 &&
               candidate.consumed_syllable.end == 2 &&
               candidate.consumed_syllable.valid &&
               candidate.score.system_frequency == 777 &&
               candidate.score.user_frequency == 55 &&
               candidate.score.token_count == 1 &&
               candidate.initial_count == 1 &&
               candidate.search_status == CandidateSearchStatus::Partial &&
               candidate.search_flags == IPC_MIXED_REPLY_BEAM_PRUNED &&
               candidate.score.continuation_exact &&
               !candidate.suppress_learning &&
               candidate.stable_id != 0,
               "MakeMixedCandidate preserves word/frequency/span/canonical/status fields");

        input.match_kind = CandidateMatchKind::MixedPrefix;
        input.search_status = CandidateSearchStatus::Deferred;
        const CandidateMeta prefix =
            CandidateAssembler::MakeMixedCandidate(input);
        Expect(prefix.type == CandidateType::Prefix &&
               prefix.score.predictive_completion &&
               prefix.match_kind == CandidateMatchKind::MixedPrefix &&
               prefix.search_status == CandidateSearchStatus::Deferred,
               "mixed prefix keeps Prefix type and Deferred completeness status");
    }

    {
        LatticeResult lattice;
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "先", 4, 1, 1, 100.0));
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "现在", 5, 2, 2, 20.0, true, true));
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "西安", 4, 3, 2, 30.0));
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "现在爱", 4, 2, 2, 0.1, true, false));
        lattice.prefixes.push_back(MakeTestLegacyCandidate(
            "现", 2, 1, 1, 15.0));
        lattice.prefixes.back().type = CandidateType::Prefix;
        lattice.prefixes.back().stable_id = MakeStableCandidateId(
            lattice.prefixes.back().type, lattice.prefixes.back().text,
            lattice.prefixes.back().consumed_raw,
            lattice.prefixes.back().consumed_syllable);

        std::vector<CandidateMeta> mixed;
        mixed.push_back(MakeTestMixedCandidate(
            "现代", 5, 2, 1, 500));
        mixed.push_back(MakeTestMixedCandidate(
            "现在", 5, 2, 1, 800)); // duplicates legacy 现在 same span
        mixed.push_back(MakeTestMixedCandidate(
            "现在去", 5, 3, 3, 800,
            0, CandidateMatchKind::MixedComposedSentence));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(IndexOfText(assembled, "先") <
               IndexOfText(assembled, "现在", CandidateSource::Legacy),
               "legacy exact word stays ahead of legacy/mixed candidates");
        Expect(CountText(assembled, "现在") == 1 &&
               IndexOfText(assembled, "现在", CandidateSource::Legacy) <
                   assembled.size(),
               "legacy same-text/same-span copy wins and mixed copy is deduped");
        Expect(IndexOfText(assembled, "现代", CandidateSource::Mixed) <
               IndexOfText(assembled, "现在爱", CandidateSource::Legacy),
               "mixed dictionary match outranks legacy speculative composition");
        Expect(IndexOfText(assembled, "现在去", CandidateSource::Mixed) <
               IndexOfText(assembled, "现在爱", CandidateSource::Legacy),
               "mixed composed sentence outranks legacy speculative composition");
        Expect(IndexOfText(assembled, "西安") <
               IndexOfText(assembled, "现代", CandidateSource::Mixed),
               "legacy coherent composition stays ahead of mixed dictionary match");
    }

    {
        LatticeResult lattice;
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "现在", 5, 2, 1, 10.0));
        std::vector<CandidateMeta> mixed;
        mixed.push_back(MakeTestMixedCandidate("现在", 4, 2, 1, 900));
        mixed.push_back(MakeTestMixedCandidate("现在", 5, 2, 1, 900));
        mixed.push_back(MakeTestMixedCandidate("现在", 5, 2, 1, 100));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(CountText(assembled, "现在") == 2,
               "same mixed text with different raw spans is retained");
        Expect(IndexOfText(assembled, "现在", CandidateSource::Legacy) <
               IndexOfText(assembled, "现在", CandidateSource::Mixed),
               "legacy copy leads same text with a different mixed span");
    }

    {
        LatticeResult lattice;
        auto legacyPrefix = MakeTestLegacyCandidate("现", 2, 1, 1, 20.0);
        legacyPrefix.type = CandidateType::Prefix;
        legacyPrefix.stable_id = MakeStableCandidateId(
            legacyPrefix.type, legacyPrefix.text, legacyPrefix.consumed_raw,
            legacyPrefix.consumed_syllable);
        lattice.prefixes.push_back(legacyPrefix);
        std::vector<CandidateMeta> mixed;
        mixed.push_back(MakeTestMixedCandidate(
            "现在", 4, 2, 1, 700, 0, CandidateMatchKind::MixedPrefix));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 1, 48);
        Expect(assembled.size() == 1 &&
               assembled.front().text == "现" &&
               assembled.front().source == CandidateSource::Legacy,
               "mixed prefix is supplementary and does not replace legacy representative");
    }

    {
        LatticeResult lattice;
        std::vector<CandidateMeta> mixed;
        for (int i = 0; i < 80; ++i) {
            MixedCandidateInput input;
            input.text = "候" + std::to_string(i);
            input.canonical_key = "hou" + std::to_string(i);
            input.canonical_syllables = "hou+" + std::to_string(i);
            input.system_frequency = 1000 - i;
            input.raw_end = 4;
            input.syllable_count = 2;
            input.token_count = 1;
            input.match_kind = CandidateMatchKind::MixedDictionaryWord;
            input.search_status = CandidateSearchStatus::Partial;
            input.search_flags = IPC_MIXED_REPLY_BEAM_PRUNED;
            mixed.push_back(CandidateAssembler::MakeMixedCandidate(input));
        }
        std::vector<CandidateMeta> mixedForTotal = mixed;
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(assembled.size() == 24,
               "long mixed candidate list is bounded by max_full quota");
        Expect(!assembled.empty() &&
               assembled.front().search_status == CandidateSearchStatus::Partial &&
               assembled.front().search_flags == IPC_MIXED_REPLY_BEAM_PRUNED,
               "mixed search completeness/flags survive candidate truncation");

        const auto totalAssembled = CandidateAssembler::Assemble(
            {}, {}, std::move(mixedForTotal), 60, 60, 48);
        Expect(totalAssembled.size() == 48,
               "long mixed candidate list is bounded by max_total");
        Expect(!totalAssembled.empty() &&
               totalAssembled.back().search_status == CandidateSearchStatus::Partial,
               "max_total truncation preserves mixed search status");
    }

    {
        LatticeResult lattice;
        std::vector<CandidateMeta> mixed;
        mixed.push_back(MakeTestMixedCandidate("低频", 4, 2, 1, 500));
        mixed.push_back(MakeTestMixedCandidate("用户词", 4, 2, 1, 500, 10000));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(!assembled.empty() && assembled.front().text == "用户词",
               "canonical user frequency reranks equal-frequency mixed candidates");
    }

    {
        LatticeResult lattice;
        MixedCandidateInput left;
        left.text = "反感";
        left.canonical_key = "fangan";
        left.canonical_syllables = "fan+gan";
        left.system_frequency = 900;
        left.raw_end = 4;
        left.syllable_count = 2;
        left.match_kind = CandidateMatchKind::MixedDictionaryWord;
        MixedCandidateInput right = left;
        right.text = "方案";
        right.canonical_syllables = "fang+an";
        std::vector<CandidateMeta> mixed;
        mixed.push_back(CandidateAssembler::MakeMixedCandidate(left));
        mixed.push_back(CandidateAssembler::MakeMixedCandidate(right));
        Expect(mixed[0].canonical_key == mixed[1].canonical_key &&
               mixed[0].canonical_syllables != mixed[1].canonical_syllables,
               "方案/反感 share canonical key but keep different syllable boundaries");
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(assembled.size() == 2,
               "方案/反感 remain distinct candidates after assembly");
    }

    {
        LatticeResult lattice;
        auto legacyPrefix = MakeTestLegacyCandidate("现", 2, 1, 1, 20.0);
        legacyPrefix.type = CandidateType::Prefix;
        legacyPrefix.stable_id = MakeStableCandidateId(
            legacyPrefix.type, legacyPrefix.text, legacyPrefix.consumed_raw,
            legacyPrefix.consumed_syllable);
        lattice.prefixes.push_back(legacyPrefix);
        std::vector<CandidateMeta> mixed;
        mixed.push_back(MakeTestMixedCandidate(
            "现在", 4, 2, 1, 700, 0, CandidateMatchKind::MixedPrefix));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(assembled.size() == 2 &&
               assembled[0].text == "现" &&
               assembled[0].source == CandidateSource::Legacy &&
               assembled[1].text == "现在" &&
               assembled[1].source == CandidateSource::Mixed,
               "mixed prefix appends after legacy prefix representative");
    }

    {
        MixedCandidateInput lower;
        lower.text = "甲候选";
        lower.canonical_key = "jia";
        lower.canonical_syllables = "jia";
        lower.system_frequency = 200;
        lower.raw_end = 3;
        lower.syllable_count = 1;
        lower.token_count = 1;
        lower.match_kind = CandidateMatchKind::MixedDictionaryWord;
        lower.mixed_source_rank = 1;
        MixedCandidateInput higher = lower;
        higher.text = "乙候选";
        higher.mixed_source_rank = 0;
        std::vector<CandidateMeta> mixed;
        mixed.push_back(CandidateAssembler::MakeMixedCandidate(lower));
        mixed.push_back(CandidateAssembler::MakeMixedCandidate(higher));
        const auto assembled = CandidateAssembler::Assemble(
            {}, {}, std::move(mixed), 24, 16, 48);
        Expect(assembled.size() == 2 && assembled[0].text == "乙候选",
               "mixed candidate preserves Service matcher order when DLL re-scores");
    }

    {
        LatticeResult lattice;
        lattice.full_sentence.push_back(MakeTestLegacyCandidate(
            "旧段落", 3, 2, 2, 10.0));
        MixedCandidateInput longer;
        longer.text = "新段落";
        longer.canonical_key = "xin";
        longer.canonical_syllables = "xin";
        longer.system_frequency = 1000;
        longer.raw_end = 4;
        longer.syllable_count = 3;
        longer.token_count = 3;
        longer.match_kind = CandidateMatchKind::MixedComposedSentence;
        longer.mixed_source_rank = 0;
        std::vector<CandidateMeta> mixed;
        mixed.push_back(CandidateAssembler::MakeMixedCandidate(longer));
        const auto assembled = CandidateAssembler::Assemble(
            std::move(lattice), {}, std::move(mixed), 24, 16, 48);
        Expect(assembled.size() == 2 && assembled[0].text == "新段落",
               "full-span mixed composed candidate outranks shorter legacy composition");
    }
}

void CheckGatingCase(PinyinSettings* settings, const std::string& input,
                     LegacyEvidenceKind expectedKind, bool expectMixedQuery,
                     const std::string& expectedLegacyTop,
                     const std::string& expectedMixedWord,
                     const std::string& expectedSyllables,
                     uint16_t expectedRawEnd) {
    auto enabled = MakeEngine(settings, true);
    TypeInput(enabled.get(), input);
    auto disabled = MakeEngine(settings, false);
    TypeInput(disabled.get(), input);

    Expect(enabled->m_lastLegacyEvidence.kind == expectedKind,
           (std::string("legacy evidence for ") + input +
            " expected " + LegacyEvidenceKindName(expectedKind) +
            " got " + LegacyEvidenceKindName(enabled->m_lastLegacyEvidence.kind)).c_str());
    Expect(SameLegacyCandidates(LegacyCandidatesOnly(enabled->m_candidates),
                                disabled->m_candidates),
           (std::string("mixed scheduling did not change legacy candidates for ") + input).c_str());
    if (!expectedLegacyTop.empty()) {
        Expect(!enabled->m_candidates.empty() &&
               enabled->m_candidates.front().text == expectedLegacyTop,
               (std::string("legacy top for ") + input + " stayed " + expectedLegacyTop).c_str());
    }

    if (expectMixedQuery) {
        Expect(enabled->m_mixedQueryAttempts >= 1,
               (std::string("mode-3 query was scheduled for ") + input).c_str());
        Expect(enabled->m_lastMixedSnapshot.valid,
               (std::string("mixed snapshot is valid/current for ") + input).c_str());
        Expect(enabled->m_lastMixedSnapshot.reply.transport == MixedQueryTransport::Ok,
               (std::string("mode-3 transport succeeded for ") + input +
                " got " + TransportName(enabled->m_lastMixedSnapshot.reply.transport)).c_str());
        Expect(enabled->m_lastMixedSnapshot.reply.HasUsableSearch(),
               (std::string("mode-3 returned usable search status for ") + input).c_str());
        if (!expectedMixedWord.empty()) {
            Expect(FindMixedCandidate(enabled->m_lastMixedSnapshot,
                                      expectedMixedWord, expectedSyllables,
                                      expectedRawEnd) != nullptr,
                   (std::string("mode-3 returned ") + expectedMixedWord +
                    " for " + input).c_str());
        }
        Expect(disabled->m_mixedQueryAttempts == 0,
               "disabled engine sent no mode-3 queries");
    } else {
        Expect(enabled->m_mixedQueryAttempts == 0,
               (std::string("gated input ") + input + " sent no mode-3 query").c_str());
        Expect(!enabled->m_lastMixedSnapshot.valid,
               (std::string("gated input ") + input + " left no mixed snapshot").c_str());
    }

    const MixedQueryDispatchState expectedState = expectMixedQuery
        ? MixedQueryDispatchState::Queried
        : MixedQueryDispatchState::ProtectedByEvidence;
    Expect(enabled->m_lastMixedDispatchState == expectedState,
           (std::string("dispatch state for ") + input).c_str());
}

void PrintPerfRows(const char* input, const std::vector<int64_t>& samples,
                   const PinyinEngine& engine) {
    if (samples.empty()) return;
    std::vector<int64_t> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    const int64_t p50 = sorted[sorted.size() / 2];
    const int64_t p95 = sorted[(std::min)(sorted.size() - 1,
                                           (sorted.size() * 95) / 100)];
    const int64_t max = sorted.back();
    const char* top = engine.m_candidates.empty()
        ? "-" : engine.m_candidates.front().text.c_str();
    LOG("PERF\t%s\tp50_us=%lld\tp95_us=%lld\tmax_us=%lld\tmixed_attempts=%llu\tmixed_status=%u\tmixed_candidates=%zu\ttop=%s\n",
        input,
        static_cast<long long>(p50),
        static_cast<long long>(p95),
        static_cast<long long>(max),
        static_cast<unsigned long long>(engine.m_mixedQueryAttempts),
        static_cast<unsigned>(engine.m_lastMixedSnapshot.reply.status),
        engine.m_lastMixedSnapshot.reply.candidates.size(),
        top);
}

void RunPerfSample(const IpcEndpoint&, PinyinSettings* settings) {
    const char* inputs[] = {
        "xianzai", "xz", "xianz", "mingt", "meiy", "xzai", "mtian",
        "xianzwobzd"
    };
    for (const char* input : inputs) {
        std::vector<int64_t> samples;
        std::unique_ptr<PinyinEngine> last;
        for (int i = 0; i < 12; ++i) {
            auto engine = MakeEngine(settings, true);
            const int64_t start = NowMicroseconds();
            TypeInput(engine.get(), input);
            samples.push_back(NowMicroseconds() - start);
            last = std::move(engine);
        }
        if (last) PrintPerfRows(input, samples, *last);
    }
}
size_t FindCandidateIndexBySpan(
    const std::vector<CandidateMeta>& candidates,
    const std::string& text,
    size_t rawEnd) {
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].text == text &&
            candidates[i].consumed_raw.end == rawEnd &&
            candidates[i].consumed_raw.begin == 0) {
            return i;
        }
    }
    return candidates.size();
}

const CandidateMeta* FindCandidateByText(
    const std::vector<CandidateMeta>& candidates,
    const std::string& text,
    CandidateSource source,
    size_t rawEnd = static_cast<size_t>(-1)) {
    for (const auto& candidate : candidates) {
        if (candidate.text != text || candidate.source != source) continue;
        if (rawEnd != static_cast<size_t>(-1) &&
            candidate.consumed_raw.end != rawEnd) continue;
        return &candidate;
    }
    return nullptr;
}

bool ValidMixedMeta(const CandidateMeta& candidate, size_t inputLength) {
    return candidate.source == CandidateSource::Mixed &&
           !candidate.text.empty() &&
           !candidate.canonical_key.empty() &&
           !candidate.canonical_syllables.empty() &&
           candidate.consumed_raw.begin == 0 &&
           candidate.consumed_raw.end > 0 &&
           candidate.consumed_raw.end <= inputLength &&
           candidate.consumed_raw.valid &&
           candidate.consumed_syllable.end > 0 &&
           candidate.consumed_syllable.valid &&
           candidate.initial_count >= 0 &&
           candidate.score.token_count > 0 &&
           candidate.search_status != CandidateSearchStatus::Unavailable &&
           !candidate.suppress_learning;
}

void TestM4LearnedRecallUnit() {
    const auto checkMatch = [](const char* key, const char* raw, bool complete,
                               size_t rawEnd, size_t syllables, int initials,
                               const char* canonical, const char* label) {
        MixedInput input;
        LearnedMixedMatch match;
        const bool parsed = ParseMixedInput(raw, &input);
        const bool matched = parsed && MatchLearnedMixedKey(key, input, &match);
        Expect(matched && match.complete_raw == complete &&
                   match.raw_end == rawEnd &&
                   match.syllable_count == syllables &&
                   match.initial_count == initials &&
                   match.canonical_syllables == canonical,
               label);
    };

    checkMatch("xianzai", "xianzai", true, 7, 2, 0, "xian+zai",
               "M4 matcher: xianzai full match");
    checkMatch("xianzai", "xianz", true, 5, 2, 1, "xian+zai",
               "M4 matcher: xianz full + initial");
    checkMatch("xianzai", "xzai", true, 4, 2, 1, "xian+zai",
               "M4 matcher: xzai initial + full");
    checkMatch("xianzai", "xz", true, 2, 2, 2, "xian+zai",
               "M4 matcher: xz initial + initial");
    checkMatch("xianzai", "xianzwo", false, 5, 2, 1, "xian+zai",
               "M4 matcher: learned word as prefix of longer input");
    checkMatch("mingtian", "mingt", true, 5, 2, 1, "ming+tian",
               "M4 matcher: mingt finds ming+tian");
    checkMatch("mingtian", "mtian", true, 5, 2, 1, "ming+tian",
               "M4 matcher: mtian finds ming+tian");
    checkMatch("meiyou", "meiy", true, 4, 2, 1, "mei+you",
               "M4 matcher: meiy finds mei+you");
    checkMatch("xianzaiwobuzhidao", "xianzwobzd", true, 10, 6, 4,
               "xian+zai+wo+bu+zhi+dao",
               "M4 matcher: mixed phrase matches all six syllables");
    checkMatch("mingtianwoxiangchimian", "mingtwoxiangchimian", true, 19, 6, 1,
               "ming+tian+wo+xiang+chi+mian",
               "M4 matcher: long mixed phrase matches canonical key");
    checkMatch("fangan", "fgan", true, 4, 2, 1, "fan+gan",
               "M4 matcher: fgan preserves fan+gan boundary");
    checkMatch("xian", "xi'an", true, 4, 2, 0, "xi+an",
               "M4 matcher: explicit xi'an boundary is respected");

    MixedInput unrelated;
    LearnedMixedMatch negative;
    Expect(ParseMixedInput("mtian", &unrelated) &&
               !MatchLearnedMixedKey("xianzai", unrelated, &negative),
           "M4 matcher: unrelated raw input does not match");
    Expect(ParseMixedInput("xz", &unrelated) &&
               !MatchLearnedMixedKey("xz", unrelated, &negative),
           "M4 matcher: legacy abbreviation key is not treated as canonical key");

    PinyinEngine engine;
    engine.m_session.replaceRawInputForTest("xzai", 4);
    MixedPinyinReply reply;
    reply.transport = MixedQueryTransport::Ok;
    reply.status = MixedSearchStatus::Partial;
    reply.flags = IPC_MIXED_REPLY_CANDIDATE_TRUNCATED;
    MixedPinyinCandidate now;
    now.word = "现在";
    now.canonical_key = "xianzai";
    now.canonical_syllables = "xian+zai";
    now.frequency = 700;
    now.raw_begin = 0;
    now.raw_end = 4;
    now.syllable_count = 2;
    now.token_count = 1;
    now.kind = static_cast<uint8_t>(MixedCandidateKind::FullDictionaryWord);
    reply.candidates.push_back(now);
    for (int i = 0; i < 47; ++i) {
        MixedPinyinCandidate candidate;
        candidate.word = "系" + std::to_string(i);
        candidate.canonical_key = "xitong" + std::to_string(i);
        candidate.canonical_syllables = "xi+tong";
        candidate.frequency = 100;
        candidate.raw_begin = 0;
        candidate.raw_end = 4;
        candidate.syllable_count = 2;
        candidate.token_count = 1;
        candidate.kind = static_cast<uint8_t>(MixedCandidateKind::FullDictionaryWord);
        reply.candidates.push_back(std::move(candidate));
    }
    engine.m_lastMixedSnapshot.valid = true;
    engine.m_lastMixedSnapshot.reply = reply;
    engine.m_userDict["xianzai"] = {{"现在", 5000}, {"现测", 1000}, {"现学", 2000}};
    engine.m_userDict["meiyou"] = {{"没有", 9999}};
    ++engine.m_userDictEpoch;
    const auto built = engine.BuildMixedCandidates(4, "");
    const size_t sameSpanNow = static_cast<size_t>(std::count_if(
        built.begin(), built.end(), [](const CandidateMeta& candidate) {
            return candidate.text == "现在" &&
                   candidate.consumed_raw.begin == 0 &&
                   candidate.consumed_raw.end == 4;
        }));
    Expect(sameSpanNow == 1,
           "M4 overlay deduplicates an already-returned learned word by span");
    const CandidateMeta* duplicate = FindCandidateByText(
        built, "现在", CandidateSource::Mixed, 4);
    Expect(duplicate && duplicate->score.user_frequency == 5000,
           "M4 overlay keeps user frequency on a returned duplicate");
    const CandidateMeta* recalled = FindCandidateByText(
        built, "现测", CandidateSource::Mixed, 4);
    const CandidateMeta* recalled2 = FindCandidateByText(
        built, "现学", CandidateSource::Mixed, 4);
    Expect(recalled && recalled->canonical_key == "xianzai" &&
               recalled->canonical_syllables == "xian+zai" &&
               recalled->score.user_frequency == 1000 &&
               recalled->match_kind == CandidateMatchKind::MixedDictionaryWord,
           "M4 overlay recalls a learned word absent from the Service reply");
    Expect(recalled2 && recalled2->score.user_frequency == 2000,
           "M4 overlay recalls multiple learned words for one canonical key");
    Expect(FindCandidateByText(built, "没有", CandidateSource::Mixed, 4) == nullptr,
           "M4 overlay does not add an unrelated learned word");

    LatticeResult emptyLattice;
    const auto assembled = CandidateAssembler::Assemble(
        std::move(emptyLattice), {}, built, 24, 16, 48);
    Expect(assembled.size() <= 48 &&
               FindCandidateByText(assembled, "现测", CandidateSource::Mixed, 4) &&
               FindCandidateByText(assembled, "现学", CandidateSource::Mixed, 4),
           "M4 recalled words survive normal final assembly");

    engine.m_session.replaceRawInputForTest("xianzwo", 7);
    engine.m_lastMixedSnapshot.reply = MixedPinyinReply{};
    engine.m_lastMixedSnapshot.reply.transport = MixedQueryTransport::Ok;
    engine.m_lastMixedSnapshot.reply.status = MixedSearchStatus::Complete;
    const auto prefixBuilt = engine.BuildMixedCandidates(7, "");
    const CandidateMeta* prefix = FindCandidateByText(
        prefixBuilt, "现测", CandidateSource::Mixed, 5);
    Expect(prefix && prefix->match_kind == CandidateMatchKind::MixedPrefix &&
               prefix->canonical_key == "xianzai" &&
               prefix->canonical_syllables == "xian+zai",
           "M4 overlay preserves raw span for a learned-word prefix");

    PinyinEngine ambiguous;
    ambiguous.m_session.replaceRawInputForTest("fgan", 4);
    ambiguous.m_lastMixedSnapshot.valid = true;
    ambiguous.m_lastMixedSnapshot.reply.transport = MixedQueryTransport::Ok;
    ambiguous.m_lastMixedSnapshot.reply.status = MixedSearchStatus::Complete;
    ambiguous.m_userDict["fangan"].push_back({"反感", 1000});
    ++ambiguous.m_userDictEpoch;
    const auto ambiguousBuilt = ambiguous.BuildMixedCandidates(4, "");
    const CandidateMeta* fan = FindCandidateByText(
        ambiguousBuilt, "反感", CandidateSource::Mixed, 4);
    Expect(fan && fan->canonical_syllables == "fan+gan",
           "M4 overlay uses raw input to disambiguate fangan boundary");

    // Force the learned-key trie to grow well past its initial reserve. This
    // catches vector reallocation bugs where a node-edge reference is retained
    // across emplace_back().
    PinyinEngine trieGrowth;
    trieGrowth.m_session.replaceRawInputForTest("xianzwobzd", 10);
    trieGrowth.m_lastMixedSnapshot.valid = true;
    trieGrowth.m_lastMixedSnapshot.reply.transport = MixedQueryTransport::Ok;
    trieGrowth.m_lastMixedSnapshot.reply.status = MixedSearchStatus::Complete;
    trieGrowth.m_userDict["xianzaiwobuzhidao"].push_back({"现测长词测试", 1000});
    for (int i = 0; i < 64; ++i) {
        std::string key = "xianzai" + std::string(24, static_cast<char>('a' + (i % 26)));
        key.push_back(static_cast<char>('a' + (i / 26)));
        trieGrowth.m_userDict[key].push_back({"较长词", 1000});
    }
    ++trieGrowth.m_userDictEpoch;
    const auto trieBuilt = trieGrowth.BuildMixedCandidates(10, "");
    const CandidateMeta* trieTarget = FindCandidateByText(
        trieBuilt, "现测长词测试", CandidateSource::Mixed, 10);
    Expect(trieTarget && trieTarget->canonical_key == "xianzaiwobuzhidao" &&
               trieTarget->canonical_syllables ==
                   "xian+zai+wo+bu+zhi+dao",
           "M4 overlay survives learned-index vector reallocation");
}

void RunT4CandidateIntegrationTests(PinyinSettings* settings) {
    // Protected exact full/abbrev inputs must remain byte-for-byte identical to
    // the disabled mixed path; se is the short complete-pinyin control.
    for (const char* input : {"xianzai", "xian", "xz", "se"}) {
        auto enabled = MakeEngine(settings, true);
        TypeInput(enabled.get(), input);
        auto disabled = MakeEngine(settings, false);
        TypeInput(disabled.get(), input);
        Expect(enabled->m_mixedQueryAttempts == 0 &&
               !enabled->m_lastMixedSnapshot.valid,
               (std::string("protected input sent no mode 3: ") + input).c_str());
        Expect(SameCandidates(enabled->m_candidates, disabled->m_candidates),
               (std::string("protected input keeps exact candidate order: ") + input).c_str());
        Expect(std::none_of(enabled->m_candidates.begin(), enabled->m_candidates.end(),
                            [](const CandidateMeta& c) {
                                return c.source == CandidateSource::Mixed;
                            }),
               (std::string("protected input has no mixed candidates: ") + input).c_str());
    }
    {
        auto se = MakeEngine(settings, true);
        TypeInput(se.get(), "se");
        Expect(!se->m_candidates.empty() &&
               se->m_candidates.front().text == "色" &&
               se->m_candidates.front().source == CandidateSource::Legacy,
               "se remains a legacy exact result");
    }

    // xianz/mingt/meiy: mixed decoding runs, but same-text/same-span copies
    // dedupe to the legacy candidate; legacy Prefix order stays unchanged.
    for (const char* input : {"xianz", "mingt", "meiy"}) {
        auto enabled = MakeEngine(settings, true);
        TypeInput(enabled.get(), input);
        auto disabled = MakeEngine(settings, false);
        TypeInput(disabled.get(), input);
        Expect(enabled->m_mixedQueryAttempts == 1 &&
               enabled->m_lastMixedSnapshot.valid,
               (std::string("prefix input scheduled mode 3: ") + input).c_str());
        Expect(SameLegacyCandidates(LegacyCandidatesOnly(enabled->m_candidates),
                                    disabled->m_candidates),
               (std::string("legacy candidate order is preserved for ") + input).c_str());
        const std::string expectedTop =
            strcmp(input, "xianz") == 0 ? "现在" :
            strcmp(input, "mingt") == 0 ? "明天" : "没有";
        Expect(!enabled->m_candidates.empty() &&
               enabled->m_candidates.front().text == expectedTop &&
               enabled->m_candidates.front().source == CandidateSource::Legacy &&
               CountText(enabled->m_candidates, expectedTop) == 1,
               (std::string("same-text mixed duplicate dedupes to legacy: ") + input).c_str());
        Expect(std::any_of(enabled->m_candidates.begin(), enabled->m_candidates.end(),
                           [](const CandidateMeta& c) {
                               return c.source == CandidateSource::Mixed;
                           }),
               (std::string("prefix input still assembles supplementary mixed candidates: ") + input).c_str());
    }

    {
        auto xzai = MakeEngine(settings, true);
        TypeInput(xzai.get(), "xzai");
        Expect(!xzai->m_candidates.empty() &&
               xzai->m_candidates.front().text == "现在" &&
               xzai->m_candidates.front().source == CandidateSource::Mixed,
               "xzai promotes mixed 现在 over legacy speculative candidates");
        const auto xzaiPage = xzai->getPageCandidates();
        Expect(!xzaiPage.empty() &&
               xzaiPage.front().text == "现在" &&
               xzaiPage.front().source == CandidateSource::Mixed,
               "xzai mixed candidate is visible through getPageCandidates");
        const CandidateMeta* now = FindCandidateByText(
            xzai->m_candidates, "现在", CandidateSource::Mixed, 4);
        Expect(now && now->canonical_key == "xianzai" &&
               now->canonical_syllables == "xian+zai" &&
               now->match_kind == CandidateMatchKind::MixedDictionaryWord &&
               now->search_status == CandidateSearchStatus::Complete,
               "xzai mixed candidate carries canonical key/boundaries and full status");
        for (const auto& candidate : xzai->m_candidates) {
            if (candidate.source == CandidateSource::Mixed) {
                Expect(ValidMixedMeta(candidate, 4),
                       "xzai assembled mixed candidate retains required fields");
            }
        }
    }

    {
        auto mtian = MakeEngine(settings, true);
        TypeInput(mtian.get(), "mtian");
        Expect(!mtian->m_candidates.empty() &&
               (mtian->m_candidates.front().text == "明天" ||
                mtian->m_candidates.front().text == "每天") &&
               mtian->m_candidates.front().source == CandidateSource::Mixed,
               "mtian resolves to a real ambiguity without hardcoded top-1");
        const auto mtianPage = mtian->getPageCandidates();
        const bool pageHasMing = std::any_of(
            mtianPage.begin(), mtianPage.end(),
            [](const CandidateMeta& c) { return c.text == "明天" && c.source == CandidateSource::Mixed; });
        const bool pageHasMei = std::any_of(
            mtianPage.begin(), mtianPage.end(),
            [](const CandidateMeta& c) { return c.text == "每天" && c.source == CandidateSource::Mixed; });
        Expect(pageHasMing && pageHasMei,
               "mtian page exposes both 明天 and 每天 candidates");
        const CandidateMeta* ming = FindCandidateByText(
            mtian->m_candidates, "明天", CandidateSource::Mixed, 5);
        const CandidateMeta* mei = FindCandidateByText(
            mtian->m_candidates, "每天", CandidateSource::Mixed, 5);
        Expect(ming && ming->canonical_syllables == "ming+tian" &&
               mei && mei->canonical_syllables == "mei+tian",
               "mtian retains both 明天(ming+tian) and 每天(mei+tian)");
        Expect(ming && mei && ming->initial_count >= 0 && mei->initial_count >= 0,
               "mtian preserves initial_count on both ambiguous candidates");

        auto learned = MakeEngine(settings, true);
        learned->m_userDict["meitian"].push_back({"每天", 100000});
        ++learned->m_userDictEpoch;
        TypeInput(learned.get(), "mtian");
        Expect(!learned->m_candidates.empty() &&
               learned->m_candidates.front().text == "每天" &&
               learned->m_candidates.front().source == CandidateSource::Mixed,
               "canonical user learning reranks mtian ambiguity without hardcoding");
    }

    {
        auto fgan = MakeEngine(settings, true);
        TypeInput(fgan.get(), "fgan");
        const CandidateMeta* fan = FindCandidateByText(
            fgan->m_candidates, "反感", CandidateSource::Mixed, 4);
        const CandidateMeta* plan = FindCandidateByText(
            fgan->m_candidates, "方案", CandidateSource::Mixed, 4);
        Expect(fan && fan->canonical_syllables == "fan+gan",
               "fgan assembles 反感(fan+gan) with real syllable boundaries");
        Expect(!plan,
               "fgan does not merge or fabricate 方案(fang+an) from a flat canonical string");
    }

    {
        auto sentence = MakeEngine(settings, true);
        TypeInput(sentence.get(), "xianzwobzd");
        Expect(!sentence->m_candidates.empty() &&
               sentence->m_candidates.front().text == "现在我不知道" &&
               sentence->m_candidates.front().source == CandidateSource::Mixed,
               "xianzwobzd promotes mixed sentence ahead of legacy speculative candidates");
        const CandidateMeta* full = FindCandidateByText(
            sentence->m_candidates, "现在我不知道", CandidateSource::Mixed, 10);
        Expect(full &&
               full->canonical_key == "xianzaiwobuzhidao" &&
               full->canonical_syllables == "xian+zai+wo+bu+zhi+dao" &&
               full->match_kind == CandidateMatchKind::MixedComposedSentence &&
               full->search_status == CandidateSearchStatus::Partial,
               "long mixed sentence keeps canonical map, 6 syllables and Partial status");
    }

    {
        auto ming = MakeEngine(settings, true);
        TypeInput(ming.get(), "mingtwoxiangchimian");
        const CandidateMeta* full = FindCandidateByText(
            ming->m_candidates, "明天我想吃面", CandidateSource::Mixed, 19);
        Expect(full &&
               full->canonical_syllables == "ming+tian+wo+xiang+chi+mian" &&
               full->match_kind == CandidateMatchKind::MixedComposedSentence,
               "mixed long phrase is assembled with full canonical syllable map");
    }

    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xzai");
        const uint64_t epochBefore = engine->m_userDictEpoch;
        const size_t userKeysBefore = engine->m_userDict.size();
        const auto plan = engine->prepareCandidateCommit(0);
        Expect(plan.has_value() && plan->candidate.source == CandidateSource::Mixed &&
               plan->candidate.canonical_key == "xianzai" &&
               plan->candidate.canonical_syllables == "xian+zai" &&
               plan->candidate.consumed_raw.end == 4 &&
               !plan->candidate.suppress_learning &&
               plan->learning_key == "xianzai",
               "mixed candidate plan uses canonical key and full raw span");
        if (plan) {
            Expect(engine->applyCandidateCommit(*plan),
                   "mixed candidate can use existing commit path with canonical learning");
            Expect(engine->m_userDictEpoch > epochBefore &&
                   engine->m_userDict.size() == userKeysBefore + 1,
                   "T5 persists canonical learning through existing user.dict v2 memory path");
            auto learned = engine->m_userDict.find("xianzai");
            Expect(learned != engine->m_userDict.end() &&
                   !learned->second.empty() &&
                   learned->second.front().first == "现在",
                   "xzai -> 现在 learns canonical xianzai");
            Expect(engine->m_userDict.find("xzai") == engine->m_userDict.end(),
                   "xzai raw mixed key is not persisted as a learning key");
        }
    }

    for (const char* input : {"xianzai", "xz", "xianz", "mingt",
                              "meiy", "xzai", "mtian", "fgan",
                              "xianzwobzd", "xianzwo", "se"}) {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), input);
        const size_t legacyCount = LegacyCandidatesOnly(engine->m_candidates).size();
        const size_t mixedCount = engine->m_candidates.size() - legacyCount;
        LOG("T4_CASE\t%s\tlegacy=%zu\tmixed=%zu\ttop=",
            input, legacyCount, mixedCount);
        for (size_t i = 0; i < engine->m_candidates.size() && i < 8; ++i) {
            const auto& candidate = engine->m_candidates[i];
            if (i) std::printf(" , ");
            std::printf("%s[%s:%s:%zu:%u]",
                        candidate.text.c_str(),
                        candidate.source == CandidateSource::Mixed ? "M" : "L",
                        candidate.canonical_key.c_str(),
                        candidate.consumed_raw.end,
                        static_cast<unsigned>(candidate.search_status));
        }
        std::printf("\n");
    }
}

void RunT5CommitAndLearningTests(PinyinSettings* settings) {
    // xianzwo -> select 现在 -> commit 现在, preserve exactly wo.
    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xianzwo");
        const size_t index = FindCandidateIndexBySpan(
            engine->m_candidates, "现在", 5);
        Expect(index < engine->m_candidates.size(),
               "xianzwo exposes mixed 现在 prefix with raw span [0,5)");
        if (index < engine->m_candidates.size()) {
            const CandidateMeta& candidate = engine->m_candidates[index];
            Expect(candidate.canonical_key == "xianzai" &&
                   candidate.canonical_syllables == "xian+zai" &&
                   candidate.consumed_raw.begin == 0 &&
                   candidate.consumed_raw.end == 5 &&
                   candidate.consumed_syllable.end == 2,
                   "xianzwo partial candidate preserves raw/canonical boundary mapping");
            const int pageSize = engine->getPageSize();
            engine->m_pageIndex = static_cast<int>(index) / pageSize;
            const auto plan = engine->prepareCandidateCommit(
                static_cast<int>(index) % pageSize);
            Expect(plan.has_value() && plan->partial &&
                   plan->confirmed_text == "现在" &&
                   plan->remaining_raw == "wo" &&
                   plan->remaining_display == "wo" &&
                   plan->remaining_cursor == 2 &&
                   plan->learning_key == "xianzai" &&
                   plan->candidate.canonical_syllables == "xian+zai",
                   "xianzwo partial plan commits 现在, leaves wo, learns xianzai");
            if (plan) {
                LOG("T5_PARTIAL\tinput=xianzwo\tconfirmed=%s\tremaining=%s\tdisplay=%s\tcursor=%zu\tlearning_key=%s\tcanonical_syllables=%s\n",
                    plan->confirmed_text.c_str(), plan->remaining_raw.c_str(),
                    plan->remaining_display.c_str(), plan->remaining_cursor,
                    plan->learning_key.c_str(),
                    plan->candidate.canonical_syllables.c_str());
            }
            if (plan) {
                Expect(engine->applyCandidateCommit(*plan),
                       "xianzwo partial commit applies through InputSession");
                Expect(engine->rawInput() == "wo" &&
                       engine->m_lookupKey == "wo" &&
                       engine->m_candidates.empty() == false,
                       "partial commit rebuilds candidate state for remaining wo");
                auto learned = engine->m_userDict.find("xianzai");
                Expect(learned != engine->m_userDict.end() &&
                       !learned->second.empty() &&
                       learned->second.front().first == "现在" &&
                       engine->m_userDict.find("xianz") == engine->m_userDict.end() &&
                       engine->m_userDict.find("xianzwo") == engine->m_userDict.end(),
                       "partial mixed commit learns canonical xianzai only");
            }
            engine->addChar('m');
            Expect(engine->rawInput() == "wom",
                   "remaining wo continues to accept appended input");
            engine->backspace();
            Expect(engine->rawInput() == "wo",
                   "remaining wo can be edited without duplication/loss");
            engine->clear();
            Expect(engine->rawInput().empty() &&
                   engine->m_candidates.empty() &&
                   !engine->m_lastMixedSnapshot.valid,
                   "clear resets partial state and stale mixed snapshot");
        }
    }

    // Append/delete/reinsert z and switch input mode while preserving raw state.
    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xianz");
        Expect(engine->rawInput() == "xianz",
               "xianz append/delete sequence starts with xianz");
        engine->addChar('a');
        engine->addChar('i');
        Expect(engine->rawInput() == "xianzai",
               "continuing ai produces xianzai");
        engine->moveLeft();
        engine->moveLeft();
        engine->moveLeft();
        engine->deleteForward();
        Expect(engine->rawInput() == "xianai",
               "deleting z at the mixed syllable boundary preserves the rest");
        engine->addChar('z');
        Expect(engine->rawInput() == "xianzai",
               "re-entering z restores xianzai without span drift");
        const auto fullPlan = engine->prepareCandidateCommit(0);
        Expect(fullPlan && !fullPlan->partial &&
               fullPlan->learning_key == "xianzai",
               "reattached xianzai remains canonical full-pinyin input");
        LOG("T5_STATE\tsequence=xianz->xianzai->xianai->xianzai\traw=%s\tmode=full\tlearning_key=%s\n",
            engine->rawInput().c_str(),
            fullPlan ? fullPlan->learning_key.c_str() : "");

        engine->clear();
        TypeInput(engine.get(), "xianz");
        settings->inputMode = InputMode::DoublePinyin;
        engine->setSettings(settings);
        Expect(engine->rawInput() == "xianz" &&
               engine->m_lastMixedDispatchState ==
                   MixedQueryDispatchState::NotApplicable,
               "mode switch preserves raw input and stops mixed state");
        settings->inputMode = InputMode::FullPinyin;
        engine->setSettings(settings);
        Expect(engine->rawInput() == "xianz" &&
               engine->m_lastMixedDispatchState == MixedQueryDispatchState::Queried,
               "switching back to full pinyin rebuilds mixed candidate state");
        LOG("T5_MODE\traw=%s\tmode=double->full\tmixed_state=rebuilt\n",
            engine->rawInput().c_str());
        settings->inputMode = InputMode::FullPinyin;
    }

    // Legacy duplicate receives canonical metadata from the mixed snapshot and
    // full commit uses canonical xianzai, never raw xianz.
    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xianz");
        const size_t index = FindCandidateIndexBySpan(
            engine->m_candidates, "现在", 5);
        Expect(index < engine->m_candidates.size() &&
               engine->m_candidates[index].source == CandidateSource::Legacy &&
               engine->m_candidates[index].canonical_key == "xianzai" &&
               engine->m_candidates[index].canonical_syllables == "xian+zai",
               "legacy same-span 现在 receives canonical metadata for learning");
        const int pageSize = engine->getPageSize();
        engine->m_pageIndex = static_cast<int>(index) / pageSize;
        const auto plan = engine->prepareCandidateCommit(
            static_cast<int>(index) % pageSize);
        Expect(plan && !plan->partial && plan->learning_key == "xianzai",
               "xianz full selection learns canonical xianzai, not raw xianz");
        if (plan) {
            engine->applyCandidateCommit(*plan);
            const auto learned = engine->m_userDict.find("xianzai");
            Expect(learned != engine->m_userDict.end() &&
                   learned->second.front().first == "现在" &&
                   engine->m_userDict.find("xianz") == engine->m_userDict.end(),
                   "xianz canonical learning does not create raw xianz record");
        }
    }

    // Same canonical word from mixed and full input reuses one record and
    // follows the existing 1000-weight increment/decay mechanism.
    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xzai");
        const auto firstPlan = engine->prepareCandidateCommit(0);
        Expect(firstPlan && firstPlan->learning_key == "xianzai",
               "xzai mixed selection learns canonical xianzai");
        if (firstPlan) {
            engine->applyCandidateCommit(*firstPlan);
        }
        engine->clear();
        TypeInput(engine.get(), "xianzai");
        const auto secondPlan = engine->prepareCandidateCommit(0);
        Expect(secondPlan && secondPlan->learning_key == "xianzai",
               "full xianzai selection reuses canonical learning key");
        if (secondPlan) {
            engine->applyCandidateCommit(*secondPlan);
        }
        auto learned = engine->m_userDict.find("xianzai");
        Expect(learned != engine->m_userDict.end() &&
               learned->second.size() == 1 &&
               learned->second.front().first == "现在" &&
               learned->second.front().second == 2000 &&
               engine->m_userDict.find("xzai") == engine->m_userDict.end(),
               "mixed/full paths share one incremented canonical user record");
    }

    // Incomplete canonical metadata must not be learned through the raw fallback.
    {
        auto engine = MakeEngine(settings, true);
        engine->session().replaceRawInputForTest("xianz", 5);
        engine->m_lookupKey = "xianz";
        CandidateMeta incomplete;
        incomplete.text = "现在";
        incomplete.type = CandidateType::FullSentence;
        incomplete.consumed_raw = {0, 5, true};
        incomplete.consumed_syllable = {0, 2, true};
        incomplete.canonical_key = "xianz";
        incomplete.canonical_syllables = "xian+z";
        incomplete.source = CandidateSource::Mixed;
        incomplete.match_kind = CandidateMatchKind::MixedDictionaryWord;
        incomplete.score.total_score = 10.0;
        incomplete.stable_id = MakeStableCandidateId(
            incomplete.type, incomplete.text, incomplete.consumed_raw,
            incomplete.consumed_syllable);
        engine->m_candidates = {incomplete};
        const auto plan = engine->prepareCandidateCommit(0);
        Expect(plan && plan->learning_key.empty(),
               "incomplete canonical key is not accepted as full learning key");
        if (plan) engine->applyCandidateCommit(*plan);
        Expect(engine->m_userDict.empty(),
               "incomplete mixed learning does not fall back to raw xianz key");

        engine->session().replaceRawInputForTest("xianz", 5);
        engine->m_lookupKey = "xianz";
        engine->m_candidates = {incomplete};
        Expect(engine->selectCandidate(0) == "现在" &&
               engine->m_userDict.empty(),
               "selectCandidate also refuses incomplete canonical learning key");
    }

    // Normal TSF full-commit path uses selectCandidate() rather than
    // applyCandidateCommit(); it must also learn the canonical key.
    {
        auto engine = MakeEngine(settings, true);
        TypeInput(engine.get(), "xzai");
        const std::string selected = engine->selectCandidate(0);
        auto learned = engine->m_userDict.find("xianzai");
        Expect(selected == "现在" &&
               learned != engine->m_userDict.end() &&
               !learned->second.empty() &&
               learned->second.front().first == "现在" &&
               engine->m_userDict.find("xzai") == engine->m_userDict.end(),
               "selectCandidate learns canonical xianzai for mixed commit");
        LOG("T5_SELECT\tselected=%s\tlearning_key=xianzai\n", selected.c_str());
    }

    // Old abbreviation/full-pinyin learning behavior remains intact when no
    // canonical mixed metadata is present.
    {
        auto abbrev = MakeEngine(settings, true);
        TypeInput(abbrev.get(), "xz");
        const auto abbrevPlan = abbrev->prepareCandidateCommit(0);
        Expect(abbrevPlan && abbrevPlan->learning_key == "xz",
               "legacy abbreviation xz keeps its old raw learning key");
        if (abbrevPlan) abbrev->applyCandidateCommit(*abbrevPlan);
        Expect(abbrev->m_userDict.find("xz") != abbrev->m_userDict.end() &&
               abbrev->m_userDict.find("xianzai") == abbrev->m_userDict.end(),
               "legacy abbreviation learning remains unchanged");

        auto full = MakeEngine(settings, true);
        TypeInput(full.get(), "xianzai");
        const auto fullPlan = full->prepareCandidateCommit(0);
        Expect(fullPlan && fullPlan->learning_key == "xianzai",
               "legacy full pinyin keeps canonical full learning key");
        if (fullPlan) full->applyCandidateCommit(*fullPlan);
        Expect(full->m_userDict.find("xianzai") != full->m_userDict.end(),
               "legacy full-pinyin learning remains unchanged");
        LOG("T5_LEARN\tlegacy_abbrev_key=xz\tlegacy_full_key=xianzai\n");
    }
}

void RunM4RecallIntegration(PinyinSettings* settings) {
    wchar_t temp[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, temp) == 0) {
        Expect(false, "M4 integration temp directory");
        return;
    }
    const std::wstring root = std::wstring(temp) + L"pinyinime_m4_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    std::wstring dictDir;
    if (!BuildFixture(root, 0, &dictDir, nullptr, true)) {
        Expect(false, "M4 integration fixture builds with 49 matching system entries");
        DeleteDirectoryFiles(root);
        return;
    }
    ServiceProcess service;
    const std::string target = M4TestWord(48);
    if (service.Start(dictDir + L"\\dict.bin")) {
        auto baseline = MakeEngine(settings, true);
        TypeInput(baseline.get(), "xzai");
        Expect(baseline->m_lastMixedSnapshot.valid &&
                   baseline->m_lastMixedSnapshot.reply.transport ==
                       MixedQueryTransport::Ok,
               "M4 integration baseline mixed query succeeds");
        Expect(FindMixedCandidate(baseline->m_lastMixedSnapshot, target,
                                  "xian+zai", 4) == nullptr,
               "M4 integration Service top-48 excludes rank-49 target");
        Expect(FindCandidateByText(baseline->m_candidates, target,
                                   CandidateSource::Mixed, 4) == nullptr,
               "M4 integration target is absent before learning");
        LOG("M4_BASELINE\traw=xzai\tservice_candidates=%zu\ttarget=%s\tfinal_candidates=%zu\n",
            baseline->m_lastMixedSnapshot.reply.candidates.size(), target.c_str(),
            baseline->m_candidates.size());

        auto learned = MakeEngine(settings, true);
        learned->m_userDict["xianzai"].push_back({target, 1000});
        ++learned->m_userDictEpoch;
        TypeInput(learned.get(), "xzai");
        Expect(FindMixedCandidate(learned->m_lastMixedSnapshot, target,
                                  "xian+zai", 4) == nullptr,
               "M4 integration Service response remains the truncated system pool");
        const CandidateMeta* recalled = FindCandidateByText(
            learned->m_candidates, target, CandidateSource::Mixed, 4);
        Expect(recalled && recalled->canonical_key == "xianzai" &&
                   recalled->canonical_syllables == "xian+zai" &&
                   recalled->score.user_frequency == 1000 &&
                   recalled->consumed_raw.end == 4,
               "M4 integration learns and recalls the rank-49 target");
        LOG("M4_RECALL\traw=xzai\ttarget=%s\tservice_candidates=%zu\tfinal_candidates=%zu\tuser_frequency=%d\n",
            target.c_str(), learned->m_lastMixedSnapshot.reply.candidates.size(),
            learned->m_candidates.size(), recalled ? recalled->score.user_frequency : 0);

        learned->m_userDict["xianzai"].push_back({"现测", 2000});
        ++learned->m_userDictEpoch;
        TypeInput(learned.get(), "xzai");
        Expect(FindCandidateByText(learned->m_candidates, target,
                                   CandidateSource::Mixed, 4) &&
                   FindCandidateByText(learned->m_candidates, "现测",
                                       CandidateSource::Mixed, 4),
               "M4 integration recalls multiple learned words together");

        learned->m_userDict["meiyou"].push_back({"没有", 9999});
        ++learned->m_userDictEpoch;
        TypeInput(learned.get(), "xzai");
        Expect(FindCandidateByText(learned->m_candidates, "没有",
                                   CandidateSource::Mixed, 4) == nullptr,
               "M4 integration rejects unrelated learned words");

        service.Stop();
        if (service.Start(dictDir + L"\\dict.bin")) {
            auto restarted = MakeEngine(settings, true);
            restarted->m_userDict = learned->m_userDict;
            ++restarted->m_userDictEpoch;
            TypeInput(restarted.get(), "xzai");
            Expect(FindCandidateByText(restarted->m_candidates, target,
                                       CandidateSource::Mixed, 4) &&
                       FindCandidateByText(restarted->m_candidates, "现测",
                                           CandidateSource::Mixed, 4),
                   "M4 integration recalls learned words after Service restart");
        } else {
            Expect(false, "M4 integration service restart");
        }
    } else {
        Expect(false, "M4 integration service starts");
    }
    service.Stop();
    DeleteDirectoryFiles(root);
}

bool RunAutoCorrectionIntegration() {
    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) {
        return Expect(false, "GetTempPathW failed for typo correction test");
    }
    const std::wstring root = std::wstring(tempRoot) +
        L"pinyinime_typo_correction_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    if (!EnsureDirectory(root)) {
        Expect(false, "created typo correction test root");
        return false;
    }
    const std::wstring fixture = root + L"\\fixture";
    std::wstring dictDir;
    if (!BuildFixture(fixture, 0, &dictDir, nullptr, false, true)) {
        Expect(false, "built typo correction fixture dictionary");
        DeleteDirectoryFiles(root);
        return false;
    }

    pinyin_typo::PinyinTypoMap typoMap;
    std::string typoError;
    if (!typoMap.loadFromFile(PINYINIME_TYPO_TSV_PATH, &typoError)) {
        Expect(false, ("loaded pinyin_typo.tsv: " + typoError).c_str());
        DeleteDirectoryFiles(root);
        return false;
    }

    ServiceProcess service;
    if (!service.Start(dictDir + L"\\dict.bin")) {
        Expect(false, "typo correction fixture service started");
        DeleteDirectoryFiles(root);
        return false;
    }

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 9;
    settings.autoPinyinCorrection = true;
    settings.mixedChineseEnglishInput = false;

    {
        auto engine = MakeEngine(&settings, false);
        engine->setPinyinTypoMap(&typoMap);
        TypeInput(engine.get(), "chng");
        const size_t changIndex = IndexOfText(engine->m_candidates, "长");
        const size_t chengIndex = IndexOfText(engine->m_candidates, "成");
        const size_t chongIndex = IndexOfText(engine->m_candidates, "重");
        Expect(changIndex < engine->m_candidates.size() &&
               chengIndex < engine->m_candidates.size() &&
               chongIndex < engine->m_candidates.size(),
               "ambiguous chng correction exposes all dictionary-backed syllables");
        Expect(changIndex < chengIndex && chengIndex < chongIndex,
               "ambiguous typo corrections are ranked by dictionary frequency");
        Expect(changIndex < engine->m_candidates.size() &&
               engine->m_candidates[changIndex].canonical_key == "chang" &&
               engine->m_candidates[changIndex].canonical_syllables == "chang",
               "typo correction carries the corrected canonical learning key");
    }
    {
        auto engine = MakeEngine(&settings, false);
        engine->setPinyinTypoMap(&typoMap);
        TypeInput(engine.get(), "mngtian");
        Expect(IndexOfText(engine->m_candidates, "明天") <
                   engine->m_candidates.size(),
               "multi-syllable typo expansion uses the normal dictionary to choose 明天");
    }
    {
        auto engine = MakeEngine(&settings, false);
        engine->setPinyinTypoMap(&typoMap);
        TypeInput(engine.get(), "nihoa");
        Expect(IndexOfText(engine->m_candidates, "你好") <
                   engine->m_candidates.size(),
               "typo correction maps nihoa through hao to 你好");
    }

    PinyinSettings offSettings = settings;
    offSettings.autoPinyinCorrection = false;
    auto baseline = MakeEngine(&offSettings, false);
    auto mappedOff = MakeEngine(&offSettings, false);
    mappedOff->setPinyinTypoMap(&typoMap);
    TypeInput(baseline.get(), "chng");
    TypeInput(mappedOff.get(), "chng");
    bool identical = baseline->m_candidates.size() == mappedOff->m_candidates.size();
    if (identical) {
        for (std::size_t i = 0; i < baseline->m_candidates.size(); ++i) {
            if (baseline->m_candidates[i].text != mappedOff->m_candidates[i].text) {
                identical = false;
                break;
            }
        }
    }
    Expect(identical, "disabled auto correction preserves baseline candidate behavior");

    {
        PinyinSettings liveSettings = settings;
        auto engine = MakeEngine(&liveSettings, false);
        engine->setPinyinTypoMap(&typoMap);
        TypeInput(engine.get(), "chng");
        const bool correctedBefore =
            IndexOfText(engine->m_candidates, "长") < engine->m_candidates.size();
        liveSettings.autoPinyinCorrection = false;
        engine->setSettings(&liveSettings);
        const bool correctedAfter =
            IndexOfText(engine->m_candidates, "长") < engine->m_candidates.size();
        Expect(correctedBefore && !correctedAfter,
               "toggling auto correction invalidates and recomputes live candidates");
    }

    service.Stop();
    DeleteDirectoryFiles(root);
    return g_failures == 0;
}

bool RunFixtureIntegration() {
    wchar_t tempRoot[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempRoot) == 0) {
        return Expect(false, "GetTempPathW failed");
    }
    const std::wstring root = std::wstring(tempRoot) +
        L"pinyinime_mixed_pinyin_t3_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    if (!EnsureDirectory(root)) {
        return Expect(false, "created temporary mixed-pinyin test root");
    }
    const std::wstring fixtureA = root + L"\\fixture_a";
    const std::wstring fixtureB = root + L"\\fixture_b";
    std::wstring dirA, dirB;
    uint64_t fpA = 0, fpB = 0;
    if (!BuildFixture(fixtureA, 0, &dirA, &fpA) ||
        !BuildFixture(fixtureB, 1, &dirB, &fpB) || fpA == fpB) {
        Expect(false, "built two distinct mixed-pinyin fixture dictionaries");
        DeleteDirectoryFiles(root);
        return false;
    }

    const IpcEndpoint endpoint = TestEndpoint();
    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;

    ServiceProcess service;
    if (!service.Start(dirA + L"\\dict.bin")) {
        Expect(false, "fixture service A started");
        DeleteDirectoryFiles(root);
        return false;
    }

    CheckGatingCase(&settings, "xianzai",
                    LegacyEvidenceKind::ExactFullPinyin, false, "现在",
                    {}, {}, 0);
    CheckGatingCase(&settings, "xian",
                    LegacyEvidenceKind::ExactFullPinyin, false, {}, {}, {}, 0);
    CheckGatingCase(&settings, "xz",
                    LegacyEvidenceKind::ExactAbbrev, false, "现在", {}, {}, 0);
    CheckGatingCase(&settings, "xianz",
                    LegacyEvidenceKind::IncompleteTail, true, "现在",
                    "现在", "xian+zai", 5);
    CheckGatingCase(&settings, "mingt",
                    LegacyEvidenceKind::IncompleteTail, true, "明天",
                    "明天", "ming+tian", 5);
    CheckGatingCase(&settings, "meiy",
                    LegacyEvidenceKind::IncompleteTail, true, "没有",
                    "没有", "mei+you", 4);
    CheckGatingCase(&settings, "xzai",
                    LegacyEvidenceKind::None, true, {},
                    "现在", "xian+zai", 4);
    CheckGatingCase(&settings, "mtian",
                    LegacyEvidenceKind::None, true, {},
                    "明天", "ming+tian", 5);
    CheckGatingCase(&settings, "fgan",
                    LegacyEvidenceKind::SpeculativeCompose, true, {},
                    "反感", "fan+gan", 4);

    {
        auto engine = MakeEngine(&settings, true);
        TypeInput(engine.get(), "xi'an");
        Expect(!engine->m_candidates.empty() &&
               engine->m_candidates.front().text == "西安",
               "explicit xi'an boundary ranks 西安 first");
    }

    {
        auto engine = MakeEngine(&settings, true);
        const auto firstEpochResults = engine->getTopCandidates("xian", 1);
        Expect(!firstEpochResults.empty(),
               "current-epoch syllable lookup populates cache");
        const uint64_t staleHitsBefore = engine->syllableCacheStats().stale_hits;
        engine->m_dict.shutdown();
        const auto oldEpochResults = engine->getTopCandidates("xian", 1);
        Expect(oldEpochResults.empty() &&
               engine->syllableCacheStats().stale_hits > staleHitsBefore,
               "old-epoch syllable cache is never reused after epoch change");
    }

    {
        auto engine = MakeEngine(&settings, true);
        TypeInput(engine.get(), "fgan");
        Expect(engine->m_lastMixedSnapshot.valid &&
               engine->m_lastMixedSnapshot.reply.transport == MixedQueryTransport::Ok,
               "fgan mixed snapshot valid");
        for (const auto& candidate : engine->m_lastMixedSnapshot.reply.candidates) {
            if (candidate.word == "方案" && candidate.raw_end == 4) {
                Expect(false, "fgan did not incorrectly match 方案(fang+an)");
            }
        }
    }

    {
        auto enabled = MakeEngine(&settings, true);
        TypeInput(enabled.get(), "xianzwobzd");
        auto disabled = MakeEngine(&settings, false);
        TypeInput(disabled.get(), "xianzwobzd");
        Expect(enabled->m_lastMixedSnapshot.valid &&
               FindMixedCandidate(enabled->m_lastMixedSnapshot,
                                  "现在我不知道",
                                  "xian+zai+wo+bu+zhi+dao", 10) != nullptr,
               "xianzwobzd mixed snapshot contains full sentence");
        Expect(SameLegacyCandidates(LegacyCandidatesOnly(enabled->m_candidates),
                                    disabled->m_candidates),
               "legacy candidate order remains unchanged after mixed sentence assembly");
        Expect(IndexOfText(enabled->m_candidates, "现在我不知道",
                           CandidateSource::Mixed) < enabled->m_candidates.size(),
               "mixed sentence is assembled into candidate list");
    }

    {
        auto engine = MakeEngine(&settings, true);
        TypeInput(engine.get(), "xzai");
        const uint64_t firstAttempts = engine->m_mixedQueryAttempts;
        Expect(firstAttempts == 1 && engine->mixedCacheSize() == 1,
               "xzai populates independent mixed cache");
        TypeInput(engine.get(), "mtian");
        const uint64_t secondAttempts = engine->m_mixedQueryAttempts;
        Expect(secondAttempts == 2, "mtian is a distinct mixed cache key");
        TypeInput(engine.get(), "xzai");
        Expect(engine->mixedCacheSize() == 2 &&
               engine->m_mixedCacheHits >= 1 &&
               engine->m_mixedQueryAttempts == secondAttempts,
               "returning to xzai restores mixed cache without new IPC");
        Expect(engine->m_lastMixedSnapshot.valid &&
               FindMixedCandidate(engine->m_lastMixedSnapshot,
                                  "现在", "xian+zai", 4) != nullptr,
               "candidate-cache hit path restores mixed snapshot");

        const uint64_t clearsBefore = engine->mixedCacheClears();
        settings.inputMode = InputMode::DoublePinyin;
        engine->setSettings(&settings);
        Expect(engine->mixedCacheSize() == 0 &&
               engine->mixedCacheClears() > clearsBefore &&
               engine->m_lastMixedDispatchState ==
                   MixedQueryDispatchState::NotApplicable,
               "switching to double pinyin clears mixed cache and skips mode 3");
        const uint64_t attemptsInDouble = engine->m_mixedQueryAttempts;
        TypeInput(engine.get(), "xzai");
        Expect(engine->m_mixedQueryAttempts == attemptsInDouble,
               "double-pinyin input sends no mode-3 query");

        settings.inputMode = InputMode::FullPinyin;
        engine->setSettings(&settings);
        TypeInput(engine.get(), "xzai");
        Expect(engine->m_mixedQueryAttempts > attemptsInDouble,
               "switching back to full pinyin re-queries mode 3");
    }
    {
        PinyinSettings stressSettings = settings;
        stressSettings.inputMode = InputMode::FullPinyin;
        auto engine = MakeEngine(&stressSettings, false);
        auto distinctKey = [](int index) {
            std::string key = "qz";
            key.push_back(static_cast<char>('a' + index % 26));
            key.push_back(static_cast<char>('a' + (index / 26) % 26));
            return key;
        };
        for (int i = 0; i < 420; ++i) {
            TypeInput(engine.get(), distinctKey(i));
        }
        const std::size_t candidateLimit = engine->candidateCacheMaxEntries();
        const std::size_t evidenceLimit = engine->legacyEvidenceCacheMaxEntries();
        Expect(engine->candidateCacheSize() == candidateLimit &&
               engine->legacyEvidenceCacheSize() == evidenceLimit &&
               engine->legacyEvidenceCacheEvictions() >= 420 - evidenceLimit,
               "distinct input stress reaches and respects both cache caps");
        TypeInput(engine.get(), "xianz");
        engine->backspace();
        Expect(engine->candidateCacheSize() <= candidateLimit &&
               engine->legacyEvidenceCacheSize() <= evidenceLimit,
               "cache remains bounded after delete while editing");
        engine->addChar('z');
        Expect(engine->candidateCacheSize() <= candidateLimit &&
               engine->legacyEvidenceCacheSize() <= evidenceLimit,
               "cache remains bounded after append while editing");
        LOG("M2_INPUT_STRESS\tcandidate_limit=%zu\tcandidate_size=%zu\tevidence_limit=%zu\tevidence_size=%zu\tevictions=%llu\tapprox_evidence_bytes=%zu\n",
            candidateLimit, engine->candidateCacheSize(),
            evidenceLimit, engine->legacyEvidenceCacheSize(),
            static_cast<unsigned long long>(engine->legacyEvidenceCacheEvictions()),
            engine->legacyEvidenceCacheApproxBytes());
        const std::string preSwitchKey =
            engine->makeCandidateCacheKey(engine->m_lookupKey);
        stressSettings.inputMode = InputMode::DoublePinyin;
        engine->setSettings(&stressSettings);
        Expect(engine->candidateCacheSize() <= 1 &&
               engine->legacyEvidenceCacheSize() <= 1 &&
               !engine->hasCandidateCacheEntry(preSwitchKey) &&
               !engine->hasLegacyEvidenceCacheEntry(preSwitchKey),
               "mode switch clears the previous cache generation before recompute");
        stressSettings.inputMode = InputMode::FullPinyin;
        engine->setSettings(&stressSettings);
        TypeInput(engine.get(), "xianzai");
        Expect(IndexOfText(engine->m_candidates, "现在") < engine->m_candidates.size() &&
               engine->candidateCacheSize() <= candidateLimit &&
               engine->legacyEvidenceCacheSize() <= evidenceLimit,
               "cache eviction does not change exact candidate correctness");
    }
    {
        auto engine = MakeEngine(&settings, true);
        const std::string deferredInput(130, 'a');
        TypeInput(engine.get(), deferredInput);
        Expect(engine->m_lastMixedDispatchState ==
                   MixedQueryDispatchState::LocalDeferred &&
               engine->m_lastMixedSnapshot.valid &&
               engine->m_lastMixedSnapshot.reply.status ==
                   MixedSearchStatus::Deferred,
               "over-budget mixed input is explicitly LocalDeferred");
        Expect(engine->mixedCacheSize() == 0 &&
               engine->candidateCacheSize() == 0 &&
               engine->legacyEvidenceCacheSize() == 0,
               "Deferred result is not cached as a complete query result");
    }
    {
        PinyinSettings vSettings = settings;
        vSettings.enableVMode = true;
        auto vEnabled = MakeEngine(&vSettings, true);
        TypeInput(vEnabled.get(), "vhelp");
        auto vDisabled = MakeEngine(&vSettings, false);
        TypeInput(vDisabled.get(), "vhelp");
        Expect(vEnabled->m_mixedQueryAttempts == 0 &&
               vEnabled->m_lastMixedDispatchState ==
                   MixedQueryDispatchState::NotApplicable &&
               SameCandidates(vEnabled->m_candidates, vDisabled->m_candidates),
               "V mode is unaffected by mixed scheduling");

        PinyinSettings fuzzySettings = settings;
        fuzzySettings.fuzzyZ_Zh = true;
        fuzzySettings.fuzzyC_Ch = true;
        fuzzySettings.fuzzyS_Sh = true;
        auto fuzzyEnabled = MakeEngine(&fuzzySettings, true);
        TypeInput(fuzzyEnabled.get(), "xianz");
        auto fuzzyDisabled = MakeEngine(&fuzzySettings, false);
        TypeInput(fuzzyDisabled.get(), "xianz");
        Expect(SameLegacyCandidates(LegacyCandidatesOnly(fuzzyEnabled->m_candidates),
                                    fuzzyDisabled->m_candidates),
               "fuzzy pinyin legacy candidate order is unchanged");

        PinyinSettings cnEnSettings = settings;
        cnEnSettings.mixedChineseEnglishInput = true;
        auto cnEnEnabled = MakeEngine(&cnEnSettings, true);
        TypeInput(cnEnEnabled.get(), "xianz");
        auto cnEnDisabled = MakeEngine(&cnEnSettings, false);
        TypeInput(cnEnDisabled.get(), "xianz");
        Expect(SameLegacyCandidates(LegacyCandidatesOnly(cnEnEnabled->m_candidates),
                                    cnEnDisabled->m_candidates),
               "legacy mixedChineseEnglishInput behavior is unchanged");
    }

    {
        auto enabled = MakeEngine(&settings, true);
        TypeInput(enabled.get(), "xianz");
        auto disabled = MakeEngine(&settings, false);
        TypeInput(disabled.get(), "xianz");
        const auto planEnabled = enabled->prepareCandidateCommit(0);
        const auto planDisabled = disabled->prepareCandidateCommit(0);
        Expect(planEnabled.has_value() && planDisabled.has_value(),
               "partial/full commit plans exist for xianz");
        if (planEnabled && planDisabled) {
            Expect(planEnabled->confirmed_text == planDisabled->confirmed_text &&
                   planEnabled->remaining_raw == planDisabled->remaining_raw &&
                   planEnabled->remaining_display == planDisabled->remaining_display &&
                   planEnabled->remaining_cursor == planDisabled->remaining_cursor &&
                   planEnabled->partial == planDisabled->partial &&
                   SameLegacyCandidateCore(planEnabled->candidate,
                                            planDisabled->candidate),
                   "mixed canonical metadata does not alter legacy commit/partial shape");
            Expect(planEnabled->learning_key == "xianzai" &&
                   planEnabled->candidate.canonical_key == "xianzai" &&
                   planDisabled->learning_key == "xianz" &&
                   planDisabled->candidate.canonical_key.empty(),
                   "xianz uses canonical xianzai when mixed metadata exists; legacy fallback remains unchanged");
            enabled->applyCandidateCommit(*planEnabled);
            disabled->applyCandidateCommit(*planDisabled);
            auto enabledLearned = enabled->m_userDict.find("xianzai");
            auto disabledLearned = disabled->m_userDict.find("xianz");
            Expect(enabledLearned != enabled->m_userDict.end() &&
                   disabledLearned != disabled->m_userDict.end() &&
                   enabled->m_userDict.find("xianz") == enabled->m_userDict.end(),
                   "canonical mixed learning is additive and does not replace legacy raw learning");
        }
    }

    RunT4CandidateIntegrationTests(&settings);
    RunT5CommitAndLearningTests(&settings);
    RunPerfSample(endpoint, &settings);

    {
        auto engine = MakeEngine(&settings, true);
        TypeInput(engine.get(), "xzai");
        const uint64_t oldFingerprint =
            engine->m_lastMixedSnapshot.reply.generation_fingerprint;
        const uint64_t oldAttempts = engine->m_mixedQueryAttempts;
        Expect(oldFingerprint == fpA && engine->mixedCacheSize() == 1,
               "fixture A fingerprint/cache established");

        service.Stop();
        if (!service.Start(dirB + L"\\dict.bin")) {
            Expect(false, "fixture service B started");
        } else {
            engine->m_dict.shutdown();
            engine->m_dict.init();
            TypeInput(engine.get(), "xzai");
            const uint64_t newFingerprint =
                engine->m_lastMixedSnapshot.reply.generation_fingerprint;
            Expect(newFingerprint == fpB && newFingerprint != oldFingerprint,
                   "Service generation fingerprint change is observed");
            Expect(engine->mixedCacheSize() == 1 &&
                   engine->mixedCacheClears() >= 1 &&
                   engine->m_mixedQueryAttempts > oldAttempts,
                   "generation change clears old caches and re-queries mode 3");
        }
    }
    service.Stop();
    {
        const std::wstring noSidecarDir = root + L"\\no_sidecar";
        EnsureDirectory(noSidecarDir);
        CopyFileW((dirA + L"\\dict.bin").c_str(),
                  (noSidecarDir + L"\\dict.bin").c_str(), FALSE);
        if (service.Start(noSidecarDir + L"\\dict.bin")) {
            auto engine = MakeEngine(&settings, true);
            TypeInput(engine.get(), "xzai");
            Expect(engine->m_dict.serviceMetadataKnown() &&
                   !engine->m_dict.mixedQuerySupported() &&
                   engine->m_dict.mixedRequestsSent() == 0 &&
                   engine->m_lastMixedDispatchState ==
                       MixedQueryDispatchState::UnsupportedService,
                   "capability=0 skips mode 3");
            const uint64_t attempts0 = engine->m_mixedQueryAttempts;
            TypeInput(engine.get(), "mingt");
            TypeInput(engine.get(), "mtian");
            TypeInput(engine.get(), "xianz");
            Expect(engine->m_mixedQueryAttempts == attempts0 &&
                   engine->m_dict.mixedRequestsSent() == 0,
                   "capability=0 is remembered and does not retry mode 3");
            Expect(!engine->m_candidates.empty(),
                   "missing sidecar preserves legacy candidates");
        } else {
            Expect(false, "missing-sidecar service started");
        }
        service.Stop();
    }

    {
        if (service.Start(dirA + L"\\dict.bin", 80)) {
            DictClient client(TestEndpoint());
            client.init();
            const auto legacy = client.find("xianzai");
            Expect(!legacy.empty() && client.mixedQuerySupported(),
                   "delayed service probes capability through legacy reply");
            const uint64_t epochBefore = client.dataEpoch();
            const int64_t start = NowMicroseconds();
            const MixedPinyinReply timedOut = client.queryMixedPinyin("xzai");
            const int64_t elapsed = NowMicroseconds() - start;
            Expect(timedOut.transport == MixedQueryTransport::Timeout &&
                   timedOut.ipc_sent && elapsed >= 35000 && elapsed < 500000,
                   "mode-3 timeout is bounded near IPC_QUERY_TIMEOUT_MS");
            Expect(client.dataEpoch() == epochBefore &&
                   client.mixedRequestsSent() == 1,
                   "mixed timeout does not mutate legacy data epoch");

            const MixedPinyinReply busy = client.queryMixedPinyin("mtian");
            Expect(busy.transport == MixedQueryTransport::Busy &&
                   client.mixedRequestsSent() == 1,
                   "new request is not published while old mode-3 request is in flight");

            const auto blockedLegacy = client.find("xianzai");
            Expect(blockedLegacy.empty() &&
                   client.lastQueryBlockedByPending() &&
                   client.dataEpoch() == epochBefore,
                   "legacy query blocked by an in-flight mixed request keeps epoch/cache");

            Sleep(45);
            const auto recoveredLegacy = client.find("xianzai");
            Expect(!recoveredLegacy.empty() &&
                   client.lastQuerySucceeded() &&
                   client.dataEpoch() == epochBefore,
                   "late mixed reply is drained before the next legacy query");
            client.shutdown();
        } else {
            Expect(false, "delayed mixed service started");
        }
        service.Stop();
    }

    {
        if (service.Start(dirA + L"\\dict.bin", 80)) {
            PinyinSettings timeoutSettings = settings;
            auto engine = MakeEngine(&timeoutSettings, true);
            TypeInput(engine.get(), "xianz");
            Expect(engine->m_dictQueriesSucceeded &&
                   !engine->m_candidates.empty() &&
                   engine->m_lastMixedSnapshot.valid &&
                   engine->m_lastMixedSnapshot.reply.transport ==
                       MixedQueryTransport::Timeout &&
                   engine->m_mixedQueryTimeouts == 1,
                   "engine mixed timeout returns legacy candidates and separate status");
            Sleep(45);
            TypeInput(engine.get(), "mtian");
            Expect(engine->m_mixedQueryAttempts == 1 &&
                   engine->m_lastMixedDispatchState ==
                       MixedQueryDispatchState::Backoff,
                   "mixed timeout enters bounded client backoff without blocking input");
            TypeInput(engine.get(), "xianzai");
            Expect(!engine->m_candidates.empty() &&
                   engine->m_candidates.front().text == "现在" &&
                   engine->m_mixedQueryAttempts == 1,
                   "engine recovers to protected exact input after mixed timeout");
        } else {
            Expect(false, "delayed service restarted for engine fault test");
        }
        service.Stop();
    }

    {
        if (service.Start(dirA + L"\\dict.bin", 500)) {
            PinyinSettings pendingSettings = settings;
            auto engine = MakeEngine(&pendingSettings, true);
            TypeInput(engine.get(), "xianz");
            Expect(engine->m_mixedQueryTimeouts == 1 &&
                   engine->m_lastMixedSnapshot.valid &&
                   engine->m_lastMixedSnapshot.reply.transport ==
                       MixedQueryTransport::Timeout,
                   "long-delay mode 3 enters Pending after one timeout");

            const std::size_t candidateBefore = engine->candidateCacheSize();
            const std::size_t evidenceBefore = engine->legacyEvidenceCacheSize();
            TypeInput(engine.get(), "mtian");
            const std::string mtianKey =
                engine->makeCandidateCacheKey(engine->m_lookupKey);
            Expect(engine->legacyQueryBlockedByMixed() &&
                   engine->candidateCacheSize() == candidateBefore &&
                   engine->legacyEvidenceCacheSize() == evidenceBefore &&
                   !engine->hasCandidateCacheEntry(mtianKey) &&
                   !engine->hasLegacyEvidenceCacheEntry(mtianKey),
                   "pending update does not cache degraded fallback/empty result");
            LOG("M3_PENDING_UPDATE\traw=mtian\tblocked=%d\tcandidate=%zu\tevidence=%zu\n",
                engine->legacyQueryBlockedByMixed() ? 1 : 0,
                engine->candidateCacheSize(), engine->legacyEvidenceCacheSize());

            TypeInput(engine.get(), "mti");
            Expect(engine->legacyQueryBlockedByMixed() &&
                   engine->candidateCacheSize() == candidateBefore &&
                   engine->legacyEvidenceCacheSize() == evidenceBefore,
                   "deleting input while pending does not cache temporary result");
            TypeInput(engine.get(), "mtian");
            Expect(engine->legacyQueryBlockedByMixed() &&
                   engine->candidateCacheSize() == candidateBefore &&
                   engine->legacyEvidenceCacheSize() == evidenceBefore,
                   "re-appending input while pending does not cache temporary result");

            pendingSettings.inputMode = InputMode::DoublePinyin;
            engine->setSettings(&pendingSettings);
            Expect(engine->candidateCacheSize() == 0 &&
                   engine->legacyEvidenceCacheSize() == 0 &&
                   engine->m_lastMixedDispatchState ==
                       MixedQueryDispatchState::NotApplicable,
                   "mode switch invalidates pending-era caches and skips mixed mode");
            pendingSettings.inputMode = InputMode::FullPinyin;
            engine->setSettings(&pendingSettings);

            Sleep(560);
            TypeInput(engine.get(), "xianzai");
            Expect(engine->m_dictQueriesSucceeded &&
                   !engine->legacyQueryBlockedByMixed() &&
                   IndexOfText(engine->m_candidates, "现在") <
                       engine->m_candidates.size(),
                   "late mixed reply is drained and next legacy query succeeds");
            Expect(engine->m_lastMixedSnapshot.request.raw_input != "xianz" &&
                   engine->m_lastMixedSnapshot.request.raw_input != "mtian",
                   "late mixed reply cannot overwrite the new input snapshot");
        } else {
            Expect(false, "long-delay service started for pending-cache test");
        }
        service.Stop();
    }

    {
        if (service.Start(dirA + L"\\dict.bin")) {
            DictClient client(TestEndpoint());
            client.init();
            Expect(!client.find("xianzai").empty() && client.mixedQuerySupported(),
                   "recovered service supports mode 3 after restart");
            const MixedPinyinReply recoveredMixed =
                client.queryMixedPinyin("mtian");
            Expect(recoveredMixed.transport == MixedQueryTransport::Ok &&
                   recoveredMixed.HasUsableSearch(),
                   "mode 3 recovers after delayed service restart");
            client.shutdown();
        } else {
            Expect(false, "recovered mixed service started");
        }
        service.Stop();
    }

    {
        if (service.Start(dirA + L"\\dict.bin", 0, true)) {
            {
                DictClient client(TestEndpoint());
                client.init();
                Expect(!client.find("xianzai").empty() &&
                       client.mixedQuerySupported(),
                       "corrupt-reply service probes capability normally");
                const uint64_t epochBefore = client.dataEpoch();
                const MixedPinyinReply bad =
                    client.queryMixedPinyin("xzai");
                Expect(bad.transport == MixedQueryTransport::ProtocolError &&
                       bad.candidates.empty() &&
                       client.dataEpoch() == epochBefore,
                       "malformed mode-3 reply is rejected without mutating legacy epoch");
                client.shutdown();
            }
            PinyinSettings badSettings = settings;
            auto engine = MakeEngine(&badSettings, true);
            TypeInput(engine.get(), "xianz");
            Expect(!engine->m_candidates.empty() &&
                   engine->m_dictQueriesSucceeded &&
                   engine->m_lastMixedSnapshot.valid &&
                   engine->m_lastMixedSnapshot.reply.transport ==
                       MixedQueryTransport::ProtocolError &&
                   engine->m_lastMixedSnapshot.reply.candidates.empty(),
                   "malformed mode-3 reply degrades to legacy candidates");
        } else {
            Expect(false, "corrupt-reply service started");
        }
        service.Stop();
    }

    RunM4RecallIntegration(&settings);
    DeleteDirectoryFiles(root);
    return g_failures == 0;
}

} // namespace

int main() {
    TestEvidenceClassifierUnit();
    TestInputAndRequestIdentityUnit();
    TestMixedCandidateAssemblerUnit();
    TestM4LearnedRecallUnit();
    RunFixtureIntegration();
    RunAutoCorrectionIntegration();
    if (g_failures == 0) {
        LOG("Mixed pinyin DLL scheduling/gating tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "Mixed pinyin DLL scheduling/gating tests failed: %d\n",
                 g_failures);
    return 1;
}
