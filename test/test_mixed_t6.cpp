// test/test_mixed_t6.cpp — T6 repeatable recall and real Service/IPC performance benchmark.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../dll/dict_client.h"
#include "../dll/input_session.h"
#include "../dll/ipc_client.h"
#include "../dll/pinyin_engine.h"
#include "../service/mixed_matcher.h"
#include "../service/mixed_service.h"
#include "../shared/dict_binary.h"
#include "../shared/mixed_index.h"
#include "../shared/mixed_input.h"
#include "../shared/pinyin_syllables.h"
#include "test_common.h"

namespace {
using Clock = std::chrono::steady_clock;

int g_failures = 0;

void LOG(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vprintf(format, args);
    va_end(args);
    std::fflush(stdout);
}

bool Fail(const char* message) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++g_failures;
    return false;
}

bool Expect(bool condition, const char* message) {
    if (!condition) Fail(message);
    return condition;
}

int64_t NowMicroseconds() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now().time_since_epoch()).count();
}

std::wstring WidenArg(const char* arg) {
    if (!arg || !*arg) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, arg, -1, nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, arg, -1, &result[0], length);
    return result;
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

double Percentile(std::vector<int64_t> values, double percent) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double pos = percent * static_cast<double>(values.size() - 1) / 100.0;
    const size_t low = static_cast<size_t>(pos);
    const size_t high = (std::min)(low + 1, values.size() - 1);
    const double fraction = pos - static_cast<double>(low);
    return static_cast<double>(values[low]) * (1.0 - fraction) +
           static_cast<double>(values[high]) * fraction;
}

double Average(const std::vector<int64_t>& values) {
    if (values.empty()) return 0.0;
    double sum = 0.0;
    for (int64_t value : values) sum += static_cast<double>(value);
    return sum / static_cast<double>(values.size());
}

int64_t Maximum(const std::vector<int64_t>& values) {
    return values.empty() ? 0 : *std::max_element(values.begin(), values.end());
}

size_t Utf8CharCount(const std::string& text) {
    size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

std::vector<std::string> Utf8Characters(const std::string& text) {
    std::vector<std::string> out;
    for (size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        size_t width = 1;
        if ((lead & 0xE0u) == 0xC0u) width = 2;
        else if ((lead & 0xF0u) == 0xE0u) width = 3;
        else if ((lead & 0xF8u) == 0xF0u) width = 4;
        if (i + width > text.size()) width = text.size() - i;
        out.push_back(text.substr(i, width));
        i += width;
    }
    return out;
}

uint64_t ProcessCpuMicroseconds(HANDLE process) {
    if (!process) return 0;
    FILETIME create{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &create, &exit, &kernel, &user)) return 0;
    auto to64 = [](const FILETIME& value) -> uint64_t {
        return (static_cast<uint64_t>(value.dwHighDateTime) << 32) |
               value.dwLowDateTime;
    };
    return (to64(kernel) + to64(user)) / 10ull;
}

struct ProcessMemory {
    uint64_t working_set = 0;
    uint64_t private_bytes = 0;
};

ProcessMemory ReadProcessMemory(HANDLE process) {
    ProcessMemory result;
    if (!process) return result;
    PROCESS_MEMORY_COUNTERS_EX counters = {};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(process,
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters))) {
        result.working_set = static_cast<uint64_t>(counters.WorkingSetSize);
        result.private_bytes = static_cast<uint64_t>(counters.PrivateUsage);
    }
    return result;
}

struct MappedFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const void* view = nullptr;
    size_t size = 0;

    ~MappedFile() { Reset(); }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile() = default;

    bool Open(const std::wstring& path) {
        Reset();
        file = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0) {
            Reset();
            return false;
        }
        size = static_cast<size_t>(fileSize.QuadPart);
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) {
            Reset();
            return false;
        }
        view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (!view) {
            Reset();
            return false;
        }
        return true;
    }

    void Reset() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        mapping = nullptr;
        view = nullptr;
        size = 0;
    }
};

std::wstring MixedSidecarPath(const std::wstring& dictPath) {
    if (dictPath.size() >= 8 &&
        dictPath.compare(dictPath.size() - 8, 8, L"dict.bin") == 0) {
        return dictPath.substr(0, dictPath.size() - 8) + L"dict_mixed.bin";
    }
    return dictPath + L"_mixed.bin";
}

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

struct ServiceProcess {
    PROCESS_INFORMATION info = {};
    bool running = false;

    ~ServiceProcess() { Stop(); }

    bool Start(const std::wstring& dictPath) {
        HANDLE stale = OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_SERVICE_READY);
        if (stale) {
            ResetEvent(stale);
            CloseHandle(stale);
        }
        const std::wstring service = ExecutableDirectory() + L"test_service.exe";
        const std::wstring command = L"\"" + service + L"\" \"" + dictPath + L"\"";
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
        for (int i = 0; i < 200; ++i) {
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
struct LexiconSample {
    std::string word;
    std::vector<uint16_t> syllables;
    int32_t frequency = 0;
};

std::string CanonicalKeyOf(const std::vector<uint16_t>& syllables) {
    std::string result;
    for (uint16_t id : syllables) {
        const std::string_view syllable = pinyin_syllables::kSyllables[id];
        result.append(syllable.data(), syllable.size());
    }
    return result;
}

std::string CanonicalSyllablesOf(const std::vector<uint16_t>& syllables) {
    std::string result;
    for (size_t i = 0; i < syllables.size(); ++i) {
        if (i > 0) result.push_back('+');
        const std::string_view syllable = pinyin_syllables::kSyllables[syllables[i]];
        result.append(syllable.data(), syllable.size());
    }
    return result;
}

bool FindSyllableId(std::string_view syllable, uint16_t* out) {
    if (!out) return false;
    for (size_t i = 0; i < std::size(pinyin_syllables::kSyllables); ++i) {
        if (pinyin_syllables::kSyllables[i] == syllable) {
            *out = static_cast<uint16_t>(i);
            return true;
        }
    }
    return false;
}

bool ParseCanonicalSyllables(const std::string& encoded,
                             std::vector<std::string>* out) {
    out->clear();
    if (encoded.empty()) return false;
    size_t start = 0;
    for (size_t i = 0; i <= encoded.size(); ++i) {
        if (i != encoded.size() && encoded[i] != '+') continue;
        if (i == start) return false;
        const std::string syllable = encoded.substr(start, i - start);
        for (unsigned char ch : syllable) {
            if (ch < 'a' || ch > 'z') return false;
        }
        uint16_t id = 0;
        if (!FindSyllableId(syllable, &id)) return false;
        out->push_back(syllable);
        start = i + 1;
    }
    return !out->empty();
}

void CollectSamplesRecursive(const pinyin_mixed::MixedIndexReader& index,
                             const BinaryDictReader& dict,
                             uint32_t node,
                             std::vector<uint16_t>& path,
                             std::mt19937_64& rng,
                             size_t reservoirSize,
                             size_t minChars,
                             size_t maxChars,
                             int32_t minFrequency,
                             std::vector<LexiconSample>& samples,
                             uint64_t& seen) {
    const pinyin_mixed::MixedIndexNode* nodes = index.nodes();
    const pinyin_mixed::MixedIndexEdge* edges = index.edges();
    const pinyin_mixed::MixedIndexTerm* terms = index.terms();
    const pinyin_mixed::MixedIndexNode& current = nodes[node];

    for (uint32_t i = 0; i < current.term_count; ++i) {
        const pinyin_mixed::MixedIndexTerm& term = terms[current.term_begin + i];
        const char* word = dict.getWord(term.word_offset);
        if (!word || !word[0]) continue;
        const size_t chars = Utf8CharCount(word);
        if (chars != path.size() || chars < minChars || chars > maxChars ||
            term.frequency < minFrequency) {
            continue;
        }
        LexiconSample sample;
        sample.word = word;
        sample.syllables = path;
        sample.frequency = term.frequency;
        ++seen;
        if (samples.size() < reservoirSize) {
            samples.push_back(std::move(sample));
        } else {
            const uint64_t slot = rng() % seen;
            if (slot < reservoirSize) samples[static_cast<size_t>(slot)] = std::move(sample);
        }
    }

    for (uint32_t i = 0; i < current.edge_count; ++i) {
        const pinyin_mixed::MixedIndexEdge& edge = edges[current.edge_begin + i];
        if (path.size() >= pinyin_mixed::kMixedIndexMaxSyllables) break;
        path.push_back(edge.syllable_id);
        CollectSamplesRecursive(index, dict, edge.child, path, rng,
                                reservoirSize, minChars, maxChars, minFrequency,
                                samples, seen);
        path.pop_back();
    }
}

bool CollectSamples(const std::wstring& dictPath,
                    const std::wstring& mixedPath,
                    size_t reservoirSize,
                    uint64_t seed,
                    size_t minChars,
                    size_t maxChars,
                    int32_t minFrequency,
                    std::vector<LexiconSample>* samples) {
    samples->clear();
    MappedFile dictMap;
    MappedFile mixedMap;
    if (!dictMap.Open(dictPath) || !mixedMap.Open(mixedPath)) {
        return Fail("cannot map real dictionary or mixed sidecar");
    }
    BinaryDictReader dict;
    if (!dict.attach(const_cast<void*>(dictMap.view))) {
        return Fail("cannot attach real dict.bin");
    }
    pinyin_mixed::MixedIndexReader index;
    std::string error;
    if (!index.attach(mixedMap.view, mixedMap.size, dictMap.view,
                      dictMap.size, &error)) {
        return Fail(("cannot attach real dict_mixed.bin: " + error).c_str());
    }
    std::mt19937_64 rng(seed);
    std::vector<uint16_t> path;
    uint64_t seen = 0;
    CollectSamplesRecursive(index, dict, 0, path, rng, reservoirSize,
                            minChars, maxChars, minFrequency, *samples, seen);
    LOG("Corpus reservoir: seen=%llu samples=%zu\n",
        static_cast<unsigned long long>(seen), samples->size());
    return !samples->empty();
}

struct EncodedCase {
    std::string input;
    std::string target;
    std::string canonical_key;
    std::string canonical_syllables;
    std::vector<uint16_t> syllables;
    size_t initial_count = 0;
};

std::string EncodeSyllables(const std::vector<uint16_t>& syllables,
                            int mode,
                            std::mt19937_64& rng,
                            size_t* initialCount = nullptr) {
    std::string out;
    size_t initials = 0;
    for (uint16_t id : syllables) {
        const std::string_view syllable = pinyin_syllables::kSyllables[id];
        const bool useInitial = syllable.size() > 1 &&
            ((mode == 1) || (mode == 2 && (rng() % 2 == 0)));
        if (useInitial) {
            out.push_back(syllable[0]);
            ++initials;
        } else {
            out.append(syllable.data(), syllable.size());
        }
    }
    if (initialCount) *initialCount = initials;
    return out;
}

EncodedCase MakeCaseFromSyllables(const std::string& target,
                                  const std::vector<uint16_t>& syllables,
                                  int mode,
                                  std::mt19937_64& rng) {
    EncodedCase c;
    c.target = target;
    c.syllables = syllables;
    c.canonical_key = CanonicalKeyOf(syllables);
    c.canonical_syllables = CanonicalSyllablesOf(syllables);
    c.input = EncodeSyllables(syllables, mode, rng, &c.initial_count);
    return c;
}

std::string BuildExactLengthMixedInput(const std::vector<LexiconSample>& samples,
                                       std::mt19937_64& rng,
                                       size_t length) {
    std::string result;
    result.reserve(length);
    while (result.size() < length) {
        const LexiconSample& sample = samples[static_cast<size_t>(
            rng() % samples.size())];
        for (uint16_t id : sample.syllables) {
            const std::string_view syllable = pinyin_syllables::kSyllables[id];
            const bool initial = syllable.size() > 1 && (rng() % 2 == 0);
            if (initial) result.push_back(syllable[0]);
            else result.append(syllable.data(), syllable.size());
            if (result.size() >= length) break;
        }
    }
    result.resize(length);
    return result;
}

bool InputCanEncodeCandidate(const MixedInput& input,
                             const std::string& canonicalSyllables,
                             uint16_t rawEnd) {
    std::vector<std::string> syllables;
    if (!ParseCanonicalSyllables(canonicalSyllables, &syllables)) return false;
    if (rawEnd > input.raw.size()) return false;
    std::vector<bool> reachable(input.raw.size() + 1, false);
    reachable[0] = true;
    for (const std::string& syllable : syllables) {
        std::vector<bool> nextReachable(input.raw.size() + 1, false);
        for (size_t pos = 0; pos <= input.raw.size(); ++pos) {
            if (!reachable[pos]) continue;
            const size_t fullEnd = pos + syllable.size();
            if (fullEnd <= input.raw.size() &&
                input.raw.compare(pos, syllable.size(), syllable) == 0) {
                bool crossing = false;
                for (uint32_t boundary : input.boundaries) {
                    if (boundary > pos && boundary < fullEnd) crossing = true;
                }
                if (!crossing) nextReachable[fullEnd] = true;
            }
            if (syllable.size() > 1 && pos < input.raw.size() &&
                input.raw[pos] == syllable[0]) {
                bool crossing = false;
                for (uint32_t boundary : input.boundaries) {
                    if (boundary > pos && boundary < pos + 1) crossing = true;
                }
                if (!crossing) nextReachable[pos + 1] = true;
            }
        }
        reachable.swap(nextReachable);
        if (std::none_of(reachable.begin(), reachable.end(),
                         [](bool value) { return value; })) {
            return false;
        }
    }
    return reachable[rawEnd];
}

template <typename CandidateT>
bool CandidateBackedByDictionary(const CandidateT& candidate,
                                 const BinaryDictReader& dict,
                                 std::unordered_map<std::string, std::unordered_set<std::string>>& cache) {
    std::vector<std::string> syllables;
    if (!ParseCanonicalSyllables(candidate.canonical_syllables, &syllables)) {
        return false;
    }
    const std::vector<std::string> chars = Utf8Characters(candidate.text);
    if (chars.size() != syllables.size()) return false;
    std::vector<bool> reachable(syllables.size() + 1, false);
    reachable[0] = true;
    for (size_t i = 0; i < syllables.size(); ++i) {
        if (!reachable[i]) continue;
        std::string flatKey;
        for (size_t j = i; j < syllables.size(); ++j) {
            flatKey += syllables[j];
            auto it = cache.find(flatKey);
            if (it == cache.end()) {
                std::unordered_set<std::string> words;
                uint32_t count = 0;
                const DictFileEntry* exact = dict.find(flatKey, count);
                if (exact) {
                    for (uint32_t k = 0; k < count; ++k) {
                        const char* word = dict.getWord(exact[k].word_offset);
                        if (word && word[0]) words.insert(word);
                    }
                }
                it = cache.emplace(flatKey, std::move(words)).first;
            }
            std::string combined;
            for (size_t k = i; k <= j; ++k) combined += chars[k];
            if (it->second.count(combined) != 0) reachable[j + 1] = true;
        }
    }
    return reachable[syllables.size()];
}

struct RecallCase {
    int case_id = 0;
    std::string kind;
    std::string encoding;
    std::string input;
    std::string target;
    std::string canonical_key;
    std::string canonical_syllables;
    std::vector<uint16_t> syllables;
    size_t initial_count = 0;
};

std::string EncodeSyllablesControlled(const std::vector<uint16_t>& syllables,
                                      int mode,
                                      std::mt19937_64& rng,
                                      size_t* initialCount) {
    std::vector<bool> useInitial(syllables.size(), false);
    for (size_t i = 0; i < syllables.size(); ++i) {
        const std::string_view syllable = pinyin_syllables::kSyllables[syllables[i]];
        if (syllable.size() <= 1) continue;
        if (mode == 1) {
            useInitial[i] = true;
        } else if (mode == 2) {
            useInitial[i] = false;
        } else if (mode == 3) {
            useInitial[i] = ((i + (rng() & 1)) % 2) == 0;
        } else {
            useInitial[i] = (rng() & 1) != 0;
        }
    }

    size_t eligible = 0;
    size_t initials = 0;
    for (size_t i = 0; i < syllables.size(); ++i) {
        if (pinyin_syllables::kSyllables[syllables[i]].size() <= 1) continue;
        ++eligible;
        if (useInitial[i]) ++initials;
    }
    // The two "mixed" modes must exercise both complete syllables and initials
    // whenever the input has at least two multi-letter syllables.
    if (mode == 0 || mode == 3) {
        if (eligible >= 2 && initials == 0) {
            for (size_t i = 0; i < syllables.size(); ++i) {
                if (pinyin_syllables::kSyllables[syllables[i]].size() > 1) {
                    useInitial[i] = true;
                    break;
                }
            }
        } else if (eligible >= 2 && initials == eligible) {
            for (size_t i = 0; i < syllables.size(); ++i) {
                if (pinyin_syllables::kSyllables[syllables[i]].size() > 1) {
                    useInitial[i] = false;
                    break;
                }
            }
        }
    }

    std::string out;
    size_t count = 0;
    for (size_t i = 0; i < syllables.size(); ++i) {
        const std::string_view syllable = pinyin_syllables::kSyllables[syllables[i]];
        if (useInitial[i] && syllable.size() > 1) {
            out.push_back(syllable[0]);
            ++count;
        } else {
            out.append(syllable.data(), syllable.size());
        }
    }
    if (initialCount) *initialCount = count;
    return out;
}

const char* EncodingName(int mode) {
    switch (mode) {
        case 0: return "balanced-mixed";
        case 1: return "all-initials";
        case 2: return "all-full";
        case 3: return "alternating-mixed";
        default: return "unknown";
    }
}

std::string JoinCanonical(const std::vector<uint16_t>& syllables) {
    return CanonicalSyllablesOf(syllables);
}

std::string CsvQuote(const std::string& value) {
    std::string out = "\"";
    for (char ch : value) {
        if (ch == '"') out.push_back('"');
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

std::vector<RecallCase> BuildSingleWordCases(const std::vector<LexiconSample>& samples,
                                             size_t count,
                                             std::mt19937_64& rng) {
    std::vector<RecallCase> out;
    out.reserve(count);
    std::unordered_set<std::string> seen;
    for (size_t i = 0; i < samples.size() && out.size() < count; ++i) {
        const LexiconSample& sample = samples[i];
        const std::string identity = sample.word + "\x1f" + JoinCanonical(sample.syllables);
        if (!seen.insert(identity).second) continue;
        const int mode = static_cast<int>(out.size() % 4);
        RecallCase item;
        item.case_id = static_cast<int>(out.size());
        item.kind = "random-word";
        item.encoding = EncodingName(mode);
        item.target = sample.word;
        item.canonical_key = CanonicalKeyOf(sample.syllables);
        item.canonical_syllables = JoinCanonical(sample.syllables);
        item.syllables = sample.syllables;
        item.input = EncodeSyllablesControlled(item.syllables, mode, rng,
                                                &item.initial_count);
        out.push_back(std::move(item));
    }
    return out;
}

std::vector<RecallCase> BuildPhraseCases(const std::vector<LexiconSample>& samples,
                                         size_t count,
                                         std::mt19937_64& rng) {
    std::vector<RecallCase> out;
    out.reserve(count);
    std::unordered_set<std::string> seen;
    size_t attempts = 0;
    while (out.size() < count && attempts++ < count * 200) {
        const LexiconSample& left = samples[static_cast<size_t>(rng() % samples.size())];
        const LexiconSample& right = samples[static_cast<size_t>(rng() % samples.size())];
        std::vector<uint16_t> syllables = left.syllables;
        syllables.insert(syllables.end(), right.syllables.begin(), right.syllables.end());
        if (syllables.empty() ||
            syllables.size() > pinyin_mixed::kMixedIndexMaxSyllables) continue;
        const std::string canonicalKey = CanonicalKeyOf(syllables);
        if (canonicalKey.size() > 52) continue;
        const std::string target = left.word + right.word;
        const std::string canonicalSyllables = JoinCanonical(syllables);
        const std::string identity = target + "\x1f" + canonicalSyllables;
        if (!seen.insert(identity).second) continue;
        const int mode = static_cast<int>(out.size() % 4);
        RecallCase item;
        item.case_id = static_cast<int>(out.size());
        item.kind = "random-phrase";
        item.encoding = EncodingName(mode);
        item.target = target;
        item.canonical_key = canonicalKey;
        item.canonical_syllables = canonicalSyllables;
        item.syllables = std::move(syllables);
        item.input = EncodeSyllablesControlled(item.syllables, mode, rng,
                                                &item.initial_count);
        out.push_back(std::move(item));
    }
    return out;
}

bool AddFixedCase(std::vector<RecallCase>* cases,
                  const char* input,
                  const char* target,
                  const char* canonicalSyllables,
                  const char* encoding) {
    std::vector<std::string> syllables;
    if (!ParseCanonicalSyllables(canonicalSyllables, &syllables)) return false;
    RecallCase item;
    item.case_id = static_cast<int>(cases->size());
    item.kind = "fixed";
    item.encoding = encoding;
    item.input = input;
    item.target = target;
    item.canonical_syllables = canonicalSyllables;
    for (const std::string& syllable : syllables) {
        item.canonical_key += syllable;
        uint16_t id = 0;
        if (!FindSyllableId(syllable, &id)) return false;
        item.syllables.push_back(id);
    }
    cases->push_back(std::move(item));
    return true;
}

std::vector<RecallCase> BuildFixedCases() {
    std::vector<RecallCase> cases;
    AddFixedCase(&cases, "xianzai", "现在", "xian+zai", "full");
    AddFixedCase(&cases, "xianz", "现在", "xian+zai", "mixed");
    AddFixedCase(&cases, "xzai", "现在", "xian+zai", "mixed");
    AddFixedCase(&cases, "xz", "现在", "xian+zai", "initials");
    AddFixedCase(&cases, "mingt", "明天", "ming+tian", "mixed");
    AddFixedCase(&cases, "mtian", "明天", "ming+tian", "mixed");
    AddFixedCase(&cases, "meiy", "没有", "mei+you", "mixed");
    AddFixedCase(&cases, "xianzwobzd", "现在我不知道",
                 "xian+zai+wo+bu+zhi+dao", "mixed");
    AddFixedCase(&cases, "mingtwoxiangchimian", "明天我想吃面",
                 "ming+tian+wo+xiang+chi+mian", "mixed");
    AddFixedCase(&cases, "zuotianmeiyxiayu", "昨天没有下雨",
                 "zuo+tian+mei+you+xia+yu", "mixed");
    AddFixedCase(&cases, "laowangwsmxihuanlai", "老王为什么喜欢来",
                 "lao+wang+wei+shen+me+xi+huan+lai", "mixed");
    AddFixedCase(&cases, "fangan", "方案", "fang+an", "full-ambiguous");
    AddFixedCase(&cases, "fangan", "反感", "fan+gan", "full-ambiguous");
    AddFixedCase(&cases, "xian", "先", "xian", "full-ambiguous");
    AddFixedCase(&cases, "xian", "西安", "xi+an", "full-ambiguous");
    AddFixedCase(&cases, "se", "色", "se", "full-ambiguous");
    return cases;
}

bool ContainsTarget(const std::vector<pinyin_mixed::MixedCandidateData>& candidates,
                    const RecallCase& item,
                    bool* top1,
                    int* rankOut = nullptr) {
    bool found = false;
    if (top1) *top1 = false;
    if (rankOut) *rankOut = -1;
    for (size_t i = 0; i < candidates.size(); ++i) {
        const pinyin_mixed::MixedCandidateData& candidate = candidates[i];
        if (candidate.text == item.target &&
            candidate.canonical_syllables == item.canonical_syllables &&
            candidate.raw_begin == 0 &&
            candidate.raw_end == item.input.size()) {
            found = true;
            if (top1) *top1 = (i == 0);
            if (rankOut) *rankOut = static_cast<int>(i);
            break;
        }
    }
    return found;
}

size_t ValidateReplyCandidates(const MixedInput& input,
                               const pinyin_mixed::MixedSearchReply& reply,
                               const BinaryDictReader& dict,
                               std::unordered_map<std::string,
                                   std::unordered_set<std::string>>& cache) {
    size_t invalid = 0;
    auto check = [&](const std::vector<pinyin_mixed::MixedCandidateData>& list) {
        for (const pinyin_mixed::MixedCandidateData& candidate : list) {
            if (!InputCanEncodeCandidate(input, candidate.canonical_syllables,
                                         candidate.raw_end) ||
                !CandidateBackedByDictionary(candidate, dict, cache)) {
                ++invalid;
            }
        }
    };
    check(reply.full_candidates);
    check(reply.prefix_candidates);
    return invalid;
}

std::string ReplySignature(const pinyin_mixed::MixedSearchReply& reply) {
    std::string out;
    auto append = [&](const std::vector<pinyin_mixed::MixedCandidateData>& list) {
        for (const pinyin_mixed::MixedCandidateData& candidate : list) {
            out += candidate.text;
            out.push_back('\x1f');
            out += candidate.canonical_syllables;
            out.push_back('\x1f');
            out += std::to_string(candidate.raw_end);
            out.push_back('\x1e');
        }
    };
    append(reply.full_candidates);
    out.push_back('\x1d');
    append(reply.prefix_candidates);
    return out;
}

struct RecallResult {
    bool rawSupported = false;
    bool foundInReturned = false;
    bool top48Found = false;
    bool top1 = false;
    bool expandedFound = false;
    int targetRank = -1;
    int expandedRank = -1;
    size_t invalidMatches = 0;
    pinyin_mixed::MixedSearchReply reply;
    int64_t elapsedUs = 0;
};

RecallResult RunOneRecallCase(const pinyin_mixed::MixedMatcher& matcher,
                              const BinaryDictReader& dict,
                              const RecallCase& item,
                              const pinyin_mixed::MixedSearchOptions& options,
                              bool diagnoseExpansion,
                              std::unordered_map<std::string,
                                  std::unordered_set<std::string>>& cache) {
    RecallResult out;
    MixedInput input;
    ParseMixedInput(item.input, &input);
    out.rawSupported = InputCanEncodeCandidate(input, item.canonical_syllables,
                                               static_cast<uint16_t>(item.input.size()));
    const int64_t start = NowMicroseconds();
    out.reply = matcher.search(input, options);
    out.elapsedUs = NowMicroseconds() - start;
    out.foundInReturned = ContainsTarget(out.reply.full_candidates, item, &out.top1,
                                         &out.targetRank);
    out.top48Found = out.foundInReturned && out.targetRank >= 0 && out.targetRank < 48;
    out.invalidMatches = ValidateReplyCandidates(input, out.reply, dict, cache);

    if (!out.top48Found && diagnoseExpansion) {
        pinyin_mixed::MixedSearchOptions expanded = options;
        expanded.max_candidates = 512;
        expanded.max_prefix_candidates = 512;
        expanded.beam_width = 64;
        expanded.max_states_per_start = 1024;
        expanded.max_total_states = 65536;
        expanded.max_matches_per_start = 1024;
        expanded.max_matches_per_end = 512;
        expanded.max_matches_per_end_syllable = 512;
        expanded.max_raw_matches_per_start = 4096;
        expanded.max_total_matches = 32768;
        expanded.max_dp_transitions = 262144;
        expanded.deadline_us = 2000000;
        expanded.hard_deadline_us = 2000000;
        expanded.full_only_deadline_us = 200000;
        expanded.refine_max_raw_bytes = 64;
        expanded.prefer_full_path = false;
        expanded.enable_refinement = false;
        pinyin_mixed::MixedSearchReply expandedReply = matcher.search(input, expanded);
        out.expandedFound = ContainsTarget(expandedReply.full_candidates, item,
                                           nullptr, &out.expandedRank);
    }
    return out;
}

pinyin_mixed::MixedSearchOptions BaselineSearchOptions() {
    pinyin_mixed::MixedSearchOptions options;
    options.max_raw_query_bytes = 64;
    options.beam_width = 24;
    options.max_states_per_start = 128;
    options.max_total_states = 4096;
    options.max_matches_per_start = 96;
    options.max_matches_per_end = 24;
    options.max_matches_per_end_syllable = 8;
    options.max_raw_matches_per_start = 512;
    options.max_total_matches = 2048;
    options.max_dp_transitions = 16384;
    options.max_candidates = 48;
    options.max_prefix_candidates = 48;
    options.deadline_us = 18000;
    options.hard_deadline_us = 22000;
    options.full_only_deadline_us = 3000;
    options.long_query_threshold_bytes = 0;
    options.long_query_deadline_us = 0;
    options.allow_initial = true;
    options.prefer_full_path = true;
    options.enable_refinement = true;
    options.refine_max_raw_bytes = 40;
    options.refine_beam_width = 32;
    options.refine_max_states_per_start = 256;
    options.refine_max_total_states = 8192;
    options.refine_max_matches_per_start = 192;
    options.refine_max_total_matches = 4096;
    options.refine_max_dp_transitions = 32768;
    return options;
}

pinyin_mixed::MixedSearchOptions RecallProfileOptions(const std::string& profile) {
    if (profile == "baseline") return BaselineSearchOptions();
    pinyin_mixed::MixedSearchOptions options;
    if (profile != "current" && profile != "prod_candidate") {
        options.adaptive_long_profile = false;
    }
    if (profile == "diag_40ms" || profile == "diag_mid" ||
        profile == "diag_budget") {
        options.deadline_us = 40000;
        options.hard_deadline_us = 45000;
        options.long_query_threshold_bytes = 48;
        options.long_query_deadline_us = 30000;
        options.max_raw_query_bytes = 128;
    }
    if (profile == "diag_budget35" || profile == "diag_beam32" ||
        profile == "diag_beam32b" || profile == "diag_mid35" ||
        profile == "diag_filter35" || profile == "diag_beam35" ||
        profile == "diag_beam40" || profile == "diag_narrow35") {
        options.deadline_us = 35000;
        options.hard_deadline_us = 40000;
        options.long_query_threshold_bytes = 48;
        options.long_query_deadline_us = 25000;
        options.max_raw_query_bytes = 128;
    }
    if (profile == "diag_mid" || profile == "diag_mid35") {
        options.beam_width = 48;
        options.max_states_per_start = 1024;
        options.max_total_states = 32768;
        options.max_terms_per_node = 32;
        options.max_complete_matches_per_start = 512;
        options.max_two_token_partners = 96;
        options.max_two_token_pairs = 8192;
        options.max_matches_per_start = 384;
        options.max_matches_per_end = 96;
        options.max_matches_per_end_syllable = 64;
        options.max_raw_matches_per_start = 4096;
        options.max_total_matches = 32768;
        options.max_dp_transitions = 131072;
    }
    if (profile == "diag_beam32" || profile == "diag_beam32b") {
        options.beam_width = 32;
        options.max_states_per_start = 768;
        options.max_total_states = 32768;
        options.max_terms_per_node = 32;
        options.max_complete_matches_per_start = 512;
        options.max_two_token_partners = 80;
        options.max_two_token_pairs = 6144;
        options.max_matches_per_start = 256;
        options.max_matches_per_end = 64;
        options.max_matches_per_end_syllable = 48;
        options.max_raw_matches_per_start = 3072;
        options.max_total_matches = 32768;
        options.max_dp_transitions = 98304;
    }
    if (profile == "diag_narrow35") {
        options.beam_width = 24;
        options.max_states_per_start = 512;
        options.max_total_states = 16384;
        options.max_terms_per_node = 16;
        options.max_complete_matches_per_start = 256;
        options.max_two_token_partners = 64;
        options.max_two_token_pairs = 4096;
        options.max_matches_per_start = 192;
        options.max_matches_per_end = 48;
        options.max_matches_per_end_syllable = 32;
        options.max_raw_matches_per_start = 2048;
        options.max_total_matches = 16384;
        options.max_dp_transitions = 65536;
    }
    if (profile == "diag_beam40") {
        options.beam_width = 40;
        options.max_states_per_start = 1024;
        options.max_total_states = 32768;
        options.max_terms_per_node = 32;
        options.max_complete_matches_per_start = 512;
        options.max_two_token_partners = 96;
        options.max_two_token_pairs = 8192;
        options.max_matches_per_start = 320;
        options.max_matches_per_end = 80;
        options.max_matches_per_end_syllable = 56;
        options.max_raw_matches_per_start = 3584;
        options.max_total_matches = 32768;
        options.max_dp_transitions = 131072;
    }
    if (profile == "diag_filter35") {
        options.max_terms_per_node = 32;
        options.max_complete_matches_per_start = 512;
        options.max_matches_per_start = 256;
        options.max_matches_per_end = 64;
        options.max_matches_per_end_syllable = 48;
        options.max_raw_matches_per_start = 3072;
        options.max_total_matches = 32768;
    }
    if (profile == "diag_beam35") {
        options.beam_width = 48;
        options.max_states_per_start = 1024;
        options.max_total_states = 32768;
        options.max_dp_transitions = 131072;
    }
    if (profile == "algo" || profile == "algo_wide" || profile == "oracle" ||
        profile == "top512_v2" || profile == "top512_wide" ||
        profile == "top512_noFilter") {
        options.deadline_us = 2000000;
        options.hard_deadline_us = 2000000;
        options.full_only_deadline_us = 200000;
        options.enable_refinement = false;
        options.prefer_full_path = false;
        options.max_raw_query_bytes = 128;
        if (profile == "algo_wide" || profile == "oracle" ||
            profile == "top512_wide" || profile == "top512_noFilter") {
            options.beam_width = 64;
            options.max_states_per_start = 2048;
            options.max_total_states = 131072;
            options.max_terms_per_node = (profile == "oracle") ? 256 : 16;
            options.max_complete_matches_per_start = (profile == "oracle") ? 512 : 64;
            options.max_matches_per_start = (profile == "oracle") ? 4096 :
                (profile == "top512_noFilter" ? 1024 : 256);
            options.max_matches_per_end = (profile == "oracle") ? 1024 :
                (profile == "top512_noFilter" ? 256 : 48);
            options.max_matches_per_end_syllable = (profile == "oracle") ? 1024 :
                (profile == "top512_noFilter" ? 256 : 32);
            options.max_raw_matches_per_start = (profile == "oracle") ? 16384 : 8192;
            options.max_total_matches = 131072;
            options.max_dp_transitions = 524288;
            if (profile == "oracle") {
                options.max_candidates = 256;
                options.max_prefix_candidates = 256;
            }
        }
        if (profile == "top512_v2" || profile == "top512_wide" ||
            profile == "top512_noFilter") {
            options.max_candidates = 512;
            options.max_prefix_candidates = 512;
        }
        if (profile == "top512_noFilter") {
            options.max_two_token_partners = 128;
            options.max_two_token_pairs = 8192;
            options.max_complete_matches_per_start = 512;
            options.max_terms_per_node = 32;
        }
    }
    if (profile == "prod_candidate") {
        options.max_raw_query_bytes = 128;
        options.beam_width = 32;
        options.max_states_per_start = 768;
        options.max_total_states = 32768;
        options.max_terms_per_node = 32;
        options.max_complete_matches_per_start = 512;
        options.max_two_token_partners = 80;
        options.max_two_token_pairs = 6144;
        options.max_matches_per_start = 256;
        options.max_matches_per_end = 64;
        options.max_matches_per_end_syllable = 48;
        options.max_raw_matches_per_start = 3072;
        options.max_total_matches = 32768;
        options.max_dp_transitions = 98304;
        options.max_candidates = 48;
        options.max_prefix_candidates = 48;
        options.deadline_us = 35000;
        options.hard_deadline_us = 40000;
        options.long_query_threshold_bytes = 48;
        options.long_query_deadline_us = 25000;
        options.enable_refinement = false;
        options.prefer_full_path = false;
    }
    if (profile == "diag_top512") {
        options.max_candidates = 512;
        options.max_prefix_candidates = 512;
        options.deadline_us = 200000;
        options.hard_deadline_us = 200000;
        options.long_query_deadline_us = 200000;
        options.enable_refinement = false;
        options.prefer_full_path = false;
    }
    if (profile == "raw_wide" || profile == "filter_wide" ||
        profile == "beam_wide" || profile == "top512" || profile == "wide") {
        options.max_raw_query_bytes = 128;
        options.beam_width = (profile == "raw_wide" || profile == "filter_wide")
            ? 24 : 64;
        options.max_states_per_start = 2048;
        options.max_total_states = 131072;
        options.max_matches_per_start = (profile == "raw_wide") ? 96 : 1024;
        options.max_matches_per_end = (profile == "raw_wide") ? 24 : 512;
        options.max_matches_per_end_syllable = (profile == "raw_wide") ? 8 : 512;
        options.max_raw_matches_per_start = 8192;
        options.max_total_matches = 131072;
        options.max_dp_transitions = 524288;
        options.max_candidates = (profile == "top512") ? 512 : 48;
        options.max_prefix_candidates = (profile == "top512") ? 512 : 48;
        options.deadline_us = 200000;
        options.hard_deadline_us = 200000;
        options.full_only_deadline_us = 50000;
        options.prefer_full_path = false;
        options.enable_refinement = false;
    }
    return options;
}

struct RecallAggregate {
    uint64_t total = 0;
    uint64_t rawSupported = 0;
    uint64_t returned = 0;
    uint64_t top48 = 0;
    uint64_t top1 = 0;
    uint64_t top3 = 0;
    uint64_t top5 = 0;
    uint64_t top10 = 0;
    double reciprocalRankSum = 0.0;
    double precisionAt5Sum = 0.0;
    uint64_t expanded = 0;
    uint64_t invalid = 0;
    uint64_t complete = 0;
    uint64_t partial = 0;
    uint64_t deferred = 0;
    uint64_t states = 0;
    uint64_t beamPruned = 0;
    std::vector<int64_t> elapsed;
};

void AccumulateRecall(RecallAggregate* agg, const RecallResult& result) {
    ++agg->total;
    if (result.rawSupported) ++agg->rawSupported;
    if (result.foundInReturned) ++agg->returned;
    if (result.top48Found) ++agg->top48;
    if (result.top1) ++agg->top1;
    if (result.targetRank >= 0 && result.targetRank < 3) ++agg->top3;
    if (result.targetRank >= 0 && result.targetRank < 5) ++agg->top5;
    if (result.targetRank >= 0 && result.targetRank < 10) ++agg->top10;
    if (result.targetRank >= 0 && result.targetRank < 48) {
        agg->reciprocalRankSum += 1.0 /
            static_cast<double>(result.targetRank + 1);
        if (result.targetRank < 5) agg->precisionAt5Sum += 0.2;
    }
    if (result.expandedFound) ++agg->expanded;
    if (result.invalidMatches) agg->invalid += result.invalidMatches;
    if (result.reply.status == MixedSearchStatus::Complete) ++agg->complete;
    else if (result.reply.status == MixedSearchStatus::Partial) ++agg->partial;
    else if (result.reply.status == MixedSearchStatus::Deferred) ++agg->deferred;
    agg->states += result.reply.states_expanded;
    agg->beamPruned += result.reply.beam_pruned;
    agg->elapsed.push_back(result.elapsedUs);
}

bool RunEditInvariance(const pinyin_mixed::MixedMatcher& matcher,
                       const BinaryDictReader& dict,
                       const RecallCase& item,
                       const pinyin_mixed::MixedSearchOptions& options,
                       std::unordered_map<std::string,
                           std::unordered_set<std::string>>& cache,
                       uint64_t* checks,
                       uint64_t* mismatches,
                       uint64_t* semanticFailures) {
    auto search = [&](const std::string& raw,
                      pinyin_mixed::MixedSearchReply* reply) -> bool {
        MixedInput input;
        if (!ParseMixedInput(raw, &input)) return false;
        *reply = matcher.search(input, options);
        if (ValidateReplyCandidates(input, *reply, dict, cache) != 0) {
            ++(*semanticFailures);
            return false;
        }
        return true;
    };
    auto checkCurrent = [&](const std::string& raw) -> bool {
        pinyin_mixed::MixedSearchReply first;
        pinyin_mixed::MixedSearchReply fresh;
        const bool firstOk = search(raw, &first);
        const bool freshOk = search(raw, &fresh);
        ++(*checks);
        if (!firstOk || !freshOk) return false;
        if (ReplySignature(first) != ReplySignature(fresh)) {
            ++(*mismatches);
            return false;
        }
        return true;
    };

    std::string current;
    bool ok = true;
    for (char ch : item.input) {
        current.push_back(ch);
        ok = checkCurrent(current) && ok;
    }
    if (current.size() > 1) {
        current.pop_back();
        ok = checkCurrent(current) && ok;
        current = item.input;
        ok = checkCurrent(current) && ok;
    }
    if (current.size() > 2) {
        const size_t middle = current.size() / 2;
        const char removed = current[middle];
        current.erase(current.begin() + static_cast<std::ptrdiff_t>(middle));
        ok = checkCurrent(current) && ok;
        current.insert(current.begin() + static_cast<std::ptrdiff_t>(middle), removed);
        ok = checkCurrent(current) && ok;
    }
    return ok;
}

bool RunRecall(const std::wstring& dictPath,
               const std::string& outputDir,
               uint64_t seed,
               size_t count,
               const std::string& profile,
               const std::string& kindFilter) {
    const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(dictPath);
    std::vector<LexiconSample> singleSamples;
    std::vector<LexiconSample> phraseSamples;
    if (!CollectSamples(dictPath, mixedPath, count, seed + 1, 2, 8, 1, &singleSamples)) {
        return false;
    }
    if (!CollectSamples(dictPath, mixedPath, 2048, seed + 2, 2, 6, 50000,
                        &phraseSamples)) {
        return false;
    }

    std::mt19937_64 rng(seed ^ 0x51A7D3F061C9B4E7ull);
    std::vector<RecallCase> cases = BuildSingleWordCases(singleSamples, count, rng);
    std::vector<RecallCase> phrases = BuildPhraseCases(phraseSamples, count, rng);
    cases.insert(cases.end(), phrases.begin(), phrases.end());
    std::vector<RecallCase> fixed = BuildFixedCases();
    for (RecallCase& item : fixed) {
        item.case_id = static_cast<int>(cases.size());
        cases.push_back(std::move(item));
    }
    if (!kindFilter.empty()) {
        cases.erase(std::remove_if(cases.begin(), cases.end(),
            [&](const RecallCase& item) { return item.kind != kindFilter; }),
            cases.end());
    }

    MappedFile dictMap;
    MappedFile mixedMap;
    if (!dictMap.Open(dictPath) || !mixedMap.Open(mixedPath)) {
        return Fail("cannot map dictionary and mixed sidecar for recall test");
    }
    BinaryDictReader dict;
    if (!dict.attach(const_cast<void*>(dictMap.view))) {
        return Fail("cannot attach dictionary for recall test");
    }
    pinyin_mixed::MixedIndexReader index;
    std::string attachError;
    if (!index.attach(mixedMap.view, mixedMap.size, dictMap.view, dictMap.size,
                      &attachError)) {
        return Fail(("cannot attach mixed sidecar for recall test: " + attachError).c_str());
    }
    pinyin_mixed::MixedMatcher matcher;
    if (!matcher.attach(index, dict, &attachError)) {
        return Fail(("cannot attach mixed matcher for recall test: " + attachError).c_str());
    }
    const pinyin_mixed::MixedSearchOptions options = RecallProfileOptions(profile);
    const bool diagnoseExpansion = (profile == "baseline");

    std::unordered_map<std::string, std::unordered_set<std::string>> dictionaryCache;
    std::string casesPath = outputDir + "\\t6-recall-cases.csv";
    std::string summaryPath = outputDir + "\\t6-recall-summary.csv";
    FILE* caseFile = nullptr;
    FILE* summaryFile = nullptr;
    fopen_s(&caseFile, casesPath.c_str(), "wb");
    fopen_s(&summaryFile, summaryPath.c_str(), "wb");
    if (!caseFile || !summaryFile) {
        if (caseFile) std::fclose(caseFile);
        if (summaryFile) std::fclose(summaryFile);
        return Fail("cannot create recall output files");
    }
    std::fprintf(caseFile,
        "case_id,kind,encoding,input,target,canonical_syllables,initial_count,raw_supported,"
        "found_in_returned,top48_found,top1_found,expanded_found,target_rank,expanded_rank,"
        "invalid_matches,status,flags,states,beam_pruned,"
        "raw_matches,candidates,elapsed_us\n");

    std::unordered_map<std::string, RecallAggregate> byGroup;
    uint64_t editChecks = 0;
    uint64_t editMismatches = 0;
    uint64_t editSemanticFailures = 0;
    size_t editWordCount = 0;
    size_t editPhraseCount = 0;
    for (const RecallCase& item : cases) {
        RecallResult result = RunOneRecallCase(matcher, dict, item, options,
                                               diagnoseExpansion, dictionaryCache);
        std::fprintf(caseFile,
            "%d,%s,%s,%s,%s,%s,%zu,%d,%d,%d,%d,%d,%d,%d,%zu,%u,%u,%llu,%llu,%llu,%zu,%lld\n",
            item.case_id, item.kind.c_str(), item.encoding.c_str(),
            CsvQuote(item.input).c_str(), CsvQuote(item.target).c_str(),
            CsvQuote(item.canonical_syllables).c_str(), item.initial_count,
            result.rawSupported ? 1 : 0, result.foundInReturned ? 1 : 0,
            result.top48Found ? 1 : 0,
            result.top1 ? 1 : 0, result.expandedFound ? 1 : 0,
            result.targetRank, result.expandedRank,
            result.invalidMatches, static_cast<uint32_t>(result.reply.status),
            result.reply.flags,
            static_cast<unsigned long long>(result.reply.states_expanded),
            static_cast<unsigned long long>(result.reply.beam_pruned),
            static_cast<unsigned long long>(result.reply.raw_matches),
            result.reply.full_candidates.size() + result.reply.prefix_candidates.size(),
            static_cast<long long>(result.elapsedUs));
        AccumulateRecall(&byGroup[item.kind], result);
        AccumulateRecall(&byGroup[item.kind + "/" + item.encoding], result);
        AccumulateRecall(&byGroup["all"], result);
        const bool testWordEdit = (item.kind == "random-word" && editWordCount < 40);
        const bool testPhraseEdit =
            (item.kind == "random-phrase" && editPhraseCount < 40);
        if (testWordEdit || testPhraseEdit) {
            RunEditInvariance(matcher, dict, item, options, dictionaryCache,
                              &editChecks, &editMismatches, &editSemanticFailures);
            if (testWordEdit) ++editWordCount;
            if (testPhraseEdit) ++editPhraseCount;
        }
    }
    std::fclose(caseFile);

    std::string editPath = outputDir + "\\t6-edit-invariance.csv";
    FILE* editFile = nullptr;
    fopen_s(&editFile, editPath.c_str(), "wb");
    if (editFile) {
        std::fprintf(editFile,
            "profile,word_cases,phrase_cases,checks,exact_mismatches,semantic_failures\n");
        std::fprintf(editFile, "%s,%zu,%zu,%llu,%llu,%llu\n",
            profile.c_str(), editWordCount, editPhraseCount,
            static_cast<unsigned long long>(editChecks),
            static_cast<unsigned long long>(editMismatches),
            static_cast<unsigned long long>(editSemanticFailures));
        std::fclose(editFile);
    }

    std::fprintf(summaryFile,
        "group,total,raw_supported,found_in_returned,top48_found,top48_rate_pct,top1_found,top1_rate_pct,"
        "expanded_found,invalid_matches,complete,partial,deferred,avg_states,avg_beam_pruned,"
        "p50_us,p95_us,top3_found,top3_rate_pct,top5_found,top5_rate_pct,"
        "top10_found,top10_rate_pct,mrr_at_48,single_target_p5,p99_us,max_us\n");
    const char* groupOrder[] = {
        "all", "random-word", "random-phrase", "fixed",
        "random-word/balanced-mixed", "random-word/all-initials",
        "random-word/all-full", "random-word/alternating-mixed",
        "random-phrase/balanced-mixed", "random-phrase/all-initials",
        "random-phrase/all-full", "random-phrase/alternating-mixed",
        "fixed/full", "fixed/mixed", "fixed/initials", "fixed/full-ambiguous"
    };
    auto emitGroup = [&](const std::string& name, const RecallAggregate& agg) {
        if (agg.total == 0) return;
        const double rate = 100.0 * static_cast<double>(agg.top48) /
                            static_cast<double>(agg.total);
        const double top1Rate = 100.0 * static_cast<double>(agg.top1) /
                                static_cast<double>(agg.total);
        const double top3Rate = 100.0 * static_cast<double>(agg.top3) /
                                static_cast<double>(agg.total);
        const double top5Rate = 100.0 * static_cast<double>(agg.top5) /
                                static_cast<double>(agg.total);
        const double top10Rate = 100.0 * static_cast<double>(agg.top10) /
                                 static_cast<double>(agg.total);
        const double mrr = agg.total
            ? agg.reciprocalRankSum / static_cast<double>(agg.total) : 0.0;
        const double p5 = agg.total
            ? agg.precisionAt5Sum / static_cast<double>(agg.total) : 0.0;
        std::vector<int64_t> elapsed = agg.elapsed;
        std::fprintf(summaryFile,
            "%s,%llu,%llu,%llu,%llu,%.2f,%llu,%.2f,%llu,%llu,%llu,%llu,%llu,%.2f,%.2f,%.1f,%.1f,"
            "%llu,%.2f,%llu,%.2f,%llu,%.2f,%.4f,%.4f,%.1f,%lld\n",
            CsvQuote(name).c_str(),
            static_cast<unsigned long long>(agg.total),
            static_cast<unsigned long long>(agg.rawSupported),
            static_cast<unsigned long long>(agg.returned),
            static_cast<unsigned long long>(agg.top48), rate,
            static_cast<unsigned long long>(agg.top1), top1Rate,
            static_cast<unsigned long long>(agg.expanded),
            static_cast<unsigned long long>(agg.invalid),
            static_cast<unsigned long long>(agg.complete),
            static_cast<unsigned long long>(agg.partial),
            static_cast<unsigned long long>(agg.deferred),
            agg.total ? static_cast<double>(agg.states) / static_cast<double>(agg.total) : 0.0,
            agg.total ? static_cast<double>(agg.beamPruned) / static_cast<double>(agg.total) : 0.0,
            Percentile(elapsed, 50), Percentile(elapsed, 95),
            static_cast<unsigned long long>(agg.top3), top3Rate,
            static_cast<unsigned long long>(agg.top5), top5Rate,
            static_cast<unsigned long long>(agg.top10), top10Rate,
            mrr, p5, Percentile(elapsed, 99),
            static_cast<long long>(Maximum(elapsed)));
    };
    for (const char* name : groupOrder) {
        auto it = byGroup.find(name);
        if (it != byGroup.end()) emitGroup(name, it->second);
    }
    std::fclose(summaryFile);
    LOG("RECALL cases=%zu edit_checks=%llu word_cases=%zu phrase_cases=%zu edit_mismatches=%llu edit_invalid=%llu\n",
        cases.size(), static_cast<unsigned long long>(editChecks),
        editWordCount, editPhraseCount,
        static_cast<unsigned long long>(editMismatches),
        static_cast<unsigned long long>(editSemanticFailures));
    auto allIt = byGroup.find("all");
    if (allIt != byGroup.end()) {
        LOG("RECALL all top48=%llu/%llu (%.2f%%) invalid=%llu\n",
            static_cast<unsigned long long>(allIt->second.top48),
            static_cast<unsigned long long>(allIt->second.total),
            100.0 * static_cast<double>(allIt->second.top48) /
                static_cast<double>(allIt->second.total),
            static_cast<unsigned long long>(allIt->second.invalid));
    }
    return editSemanticFailures == 0 && allIt != byGroup.end();
}

bool ProbeSingleCase(const std::wstring& dictPath, const std::string& raw,
                     const std::string& profile) {
    const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(dictPath);
    MappedFile dictMap;
    MappedFile mixedMap;
    if (!dictMap.Open(dictPath) || !mixedMap.Open(mixedPath)) {
        return Fail("cannot map dictionary and sidecar for probe");
    }
    BinaryDictReader dict;
    if (!dict.attach(const_cast<void*>(dictMap.view))) {
        return Fail("cannot attach dictionary for probe");
    }
    pinyin_mixed::MixedIndexReader index;
    std::string error;
    if (!index.attach(mixedMap.view, mixedMap.size, dictMap.view, dictMap.size, &error)) {
        return Fail(("cannot attach mixed index for probe: " + error).c_str());
    }
    pinyin_mixed::MixedMatcher matcher;
    if (!matcher.attach(index, dict, &error)) {
        return Fail(("cannot attach mixed matcher for probe: " + error).c_str());
    }
    MixedInput input;
    if (!ParseMixedInput(raw, &input)) return Fail("probe input is invalid");
    const pinyin_mixed::MixedSearchOptions options = RecallProfileOptions(profile);
    pinyin_mixed::MixedSearchReply reply = matcher.search(input, options);
    LOG("PROBE raw=%s status=%u flags=%u states=%llu beam=%llu raw_matches=%llu full=%zu prefix=%zu\n",
        raw.c_str(), static_cast<uint32_t>(reply.status), reply.flags,
        static_cast<unsigned long long>(reply.states_expanded),
        static_cast<unsigned long long>(reply.beam_pruned),
        static_cast<unsigned long long>(reply.raw_matches),
        reply.full_candidates.size(), reply.prefix_candidates.size());
    for (size_t i = 0; i < reply.full_candidates.size(); ++i) {
        const auto& c = reply.full_candidates[i];
        LOG("FULL %zu text=%s canonical=%s tokens=%u freq=%d score=%.3f initial=%u\n",
            i, c.text.c_str(), c.canonical_syllables.c_str(), c.token_count,
            c.frequency, c.score, c.initial_count);
    }
    for (size_t i = 0; i < reply.prefix_candidates.size(); ++i) {
        const auto& c = reply.prefix_candidates[i];
        LOG("PREFIX %zu end=%u text=%s canonical=%s tokens=%u freq=%d score=%.3f\n",
            i, c.raw_end, c.text.c_str(), c.canonical_syllables.c_str(),
            c.token_count, c.frequency, c.score);
    }
    return true;
}

std::string BuildFixedPerfInput(size_t length) {
    static const char kSeed[] = "xianzwobzd";
    std::string input;
    while (input.size() < length) input += kSeed;
    input.resize(length);
    return input;
}

bool WaitForTestServiceIdle(DWORD timeoutMs) {
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, TEST_IPC_MAPPING);
    if (!mapping) return false;
    void* base = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!base) {
        CloseHandle(mapping);
        return false;
    }
    IpcHeader* hdr = ipcHeader(base);
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool idle = false;
    while (GetTickCount64() <= deadline) {
        const LONG status = *reinterpret_cast<volatile const LONG*>(&hdr->status);
        if (status == IPC_STATUS_IDLE) {
            idle = true;
            break;
        }
        Sleep(1);
    }
    UnmapViewOfFile(base);
    CloseHandle(mapping);
    return idle;
}

struct PerfSample {
    int length = 0;
    int iteration = 0;
    int64_t directIpcUs = 0;
    int64_t directSearchUs = 0;
    int64_t e2eUs = 0;
    int64_t directCpuServiceUs = 0;
    int64_t e2eCpuServiceUs = 0;
    int64_t directCpuTestUs = 0;
    int64_t e2eCpuTestUs = 0;
    uint64_t serviceWorkingSet = 0;
    uint64_t servicePrivate = 0;
    uint64_t testWorkingSet = 0;
    uint64_t testPrivate = 0;
    uint32_t directIpcBytes = 0;
    uint32_t directIpcCount = 0;
    uint32_t directStates = 0;
    uint32_t directBeamPruned = 0;
    uint32_t directCandidates = 0;
    uint32_t directStatus = 4;
    uint32_t directFlags = 0;
    uint32_t directTransport = 255;
    uint32_t directError = 0;
    bool directTimeout = false;
    uint32_t e2eIpcCount = 0;
    uint32_t e2eIpcBytes = 0;
    uint32_t e2eSearchUs = 0;
    uint32_t e2eStates = 0;
    uint32_t e2eBeamPruned = 0;
    uint32_t e2eCandidates = 0;
    uint32_t e2eStatus = 4;
    uint32_t e2eFlags = 0;
    uint32_t e2eTransport = 255;
    uint32_t e2eError = 0;
    bool e2eDispatched = false;
    bool e2eTimeout = false;
    bool e2eDictReady = false;
    bool serviceAlive = true;
};

struct PerfSummary {
    int length = 0;
    int iterations = 0;
    std::vector<int64_t> e2e;
    std::vector<int64_t> ipc;
    std::vector<int64_t> search;
    std::vector<int64_t> directCpuService;
    std::vector<int64_t> e2eCpuService;
    std::vector<int64_t> directCpuTest;
    std::vector<int64_t> e2eCpuTest;
    uint64_t maxServiceWs = 0;
    uint64_t maxServicePrivate = 0;
    uint64_t maxTestWs = 0;
    uint64_t maxTestPrivate = 0;
    uint64_t ipcTotal = 0;
    uint64_t e2eIpcTotal = 0;
    uint64_t ipcBytesTotal = 0;
    uint32_t maxIpcBytes = 0;
    uint64_t statesTotal = 0;
    uint64_t beamTotal = 0;
    uint64_t candidatesTotal = 0;
    uint64_t e2eStatesTotal = 0;
    uint64_t e2eBeamTotal = 0;
    uint64_t e2eCandidatesTotal = 0;
    uint32_t complete = 0;
    uint32_t partial = 0;
    uint32_t deferred = 0;
    uint32_t other = 0;
    uint32_t e2eComplete = 0;
    uint32_t e2ePartial = 0;
    uint32_t e2eDeferred = 0;
    uint32_t e2eOther = 0;
    uint32_t timeoutCount = 0;
    uint32_t e2eTimeoutCount = 0;
    uint32_t e2eDispatched = 0;
};

void AddPerfSample(PerfSummary* summary, const PerfSample& sample) {
    summary->iterations++;
    summary->e2e.push_back(sample.e2eUs);
    summary->ipc.push_back(sample.directIpcUs);
    summary->search.push_back(sample.directSearchUs);
    summary->directCpuService.push_back(sample.directCpuServiceUs);
    summary->e2eCpuService.push_back(sample.e2eCpuServiceUs);
    summary->directCpuTest.push_back(sample.directCpuTestUs);
    summary->e2eCpuTest.push_back(sample.e2eCpuTestUs);
    summary->maxServiceWs = (std::max)(summary->maxServiceWs, sample.serviceWorkingSet);
    summary->maxServicePrivate = (std::max)(summary->maxServicePrivate, sample.servicePrivate);
    summary->maxTestWs = (std::max)(summary->maxTestWs, sample.testWorkingSet);
    summary->maxTestPrivate = (std::max)(summary->maxTestPrivate, sample.testPrivate);
    summary->ipcTotal += sample.directIpcCount;
    summary->e2eIpcTotal += sample.e2eIpcCount;
    summary->ipcBytesTotal += sample.directIpcBytes;
    summary->maxIpcBytes = (std::max)(summary->maxIpcBytes, sample.directIpcBytes);
    summary->statesTotal += sample.directStates;
    summary->beamTotal += sample.directBeamPruned;
    summary->candidatesTotal += sample.directCandidates;
    summary->e2eStatesTotal += sample.e2eStates;
    summary->e2eBeamTotal += sample.e2eBeamPruned;
    summary->e2eCandidatesTotal += sample.e2eCandidates;
    switch (sample.directStatus) {
        case 0: ++summary->complete; break;
        case 1: ++summary->partial; break;
        case 2: ++summary->deferred; break;
        default: ++summary->other; break;
    }
    switch (sample.e2eStatus) {
        case 0: ++summary->e2eComplete; break;
        case 1: ++summary->e2ePartial; break;
        case 2: ++summary->e2eDeferred; break;
        default: ++summary->e2eOther; break;
    }
    if (sample.directTimeout) ++summary->timeoutCount;
    if (sample.e2eTimeout) ++summary->e2eTimeoutCount;
    if (sample.e2eDispatched) ++summary->e2eDispatched;
}

int64_t SumVector(const std::vector<int64_t>& values) {
    int64_t sum = 0;
    for (int64_t value : values) sum += value;
    return sum;
}

bool RunPerf(const std::wstring& dictPath,
             const std::string& outputDir,
             int iterations,
             const std::string& profile) {
    if (iterations < 1) iterations = 100;
    const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(dictPath);
    if (GetFileAttributesW(dictPath.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(mixedPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return Fail("performance dictionary or mixed sidecar is missing");
    }

    std::vector<LexiconSample> diverseSamples;
    if (profile == "diverse") {
        if (!CollectSamples(dictPath, mixedPath, 1000, 0x6D69786564ull,
                            2, 8, 1, &diverseSamples)) {
            return false;
        }
    }

    ServiceProcess service;
    if (!service.Start(dictPath)) return Fail("performance test service did not start");
    DictClient client(TestEndpoint());
    client.init();
    if (!client.isReady()) return Fail("performance test client could not connect");
    // Any legacy query probes the Service capability/reply magic before mode 3.
    client.find("xian");
    if (!client.serviceMetadataKnown() || !client.mixedQuerySupported()) {
        return Fail("performance service did not expose mixed query capability");
    }

    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;
    auto makeEngine = [&]() {
        auto created = std::make_unique<PinyinEngine>();
        created->m_dict = DictClient(TestEndpoint());
        created->m_dict.init();
        created->setSettings(&settings);
        created->m_mixedPinyinSchedulingEnabled = (profile != "legacy");
        // Probe the reply capability outside the measured region, matching
        // activation of a fresh TextService instance.
        created->m_dict.find("xian");
        return created;
    };
    {
        auto warmEngine = makeEngine();
        warmEngine->session().replaceRawInputForTest("xianz", 5);
        warmEngine->updateCandidates();
        WaitForTestServiceIdle(250);
    }

    std::string rawPath = outputDir + "\\t6-perf-raw.csv";
    std::string summaryPath = outputDir + "\\t6-perf-summary.csv";
    FILE* rawFile = nullptr;
    FILE* summaryFile = nullptr;
    fopen_s(&rawFile, rawPath.c_str(), "wb");
    fopen_s(&summaryFile, summaryPath.c_str(), "wb");
    if (!rawFile || !summaryFile) {
        if (rawFile) std::fclose(rawFile);
        if (summaryFile) std::fclose(summaryFile);
        return Fail("cannot create performance output files");
    }
    std::fprintf(rawFile,
        "profile,length,iteration,direct_ipc_us,direct_search_us,direct_ipc_bytes,"
        "direct_ipc_count,direct_states,direct_beam_pruned,direct_candidates,"
        "direct_status,direct_flags,direct_transport,direct_error,direct_timeout,"
        "e2e_us,e2e_mixed_ipc_count,"
        "e2e_search_us,e2e_ipc_bytes,e2e_states,e2e_beam_pruned,e2e_candidates,"
        "e2e_status,e2e_flags,e2e_transport,e2e_error,e2e_mixed_dispatched,e2e_timeout,"
        "e2e_dict_ready,"
        "direct_cpu_service_us,e2e_cpu_service_us,direct_cpu_test_us,e2e_cpu_test_us,"
        "service_ws_bytes,service_private_bytes,test_ws_bytes,test_private_bytes,"
        "service_alive\n");

    const int lengths[] = {10, 20, 40, 60, 100};
    std::vector<PerfSummary> summaries;
    summaries.reserve(std::size(lengths));
    std::mt19937_64 diverseRng(0x54494D455f523100ull);
    for (int length : lengths) {
        std::string input;
        if (profile == "diverse" && !diverseSamples.empty()) {
            input = BuildExactLengthMixedInput(diverseSamples, diverseRng,
                                               static_cast<size_t>(length));
        }
        if (input.size() != static_cast<size_t>(length)) {
            input = BuildFixedPerfInput(static_cast<size_t>(length));
        }
        for (int warm = 0; warm < 5; ++warm) {
            client.queryMixedPinyin(input);
            WaitForTestServiceIdle(250);
        }
        auto engine = makeEngine();
        auto primeEngine = [&](PinyinEngine* target) {
            WaitForTestServiceIdle(500);
            target->clearCandidateCache();
            target->clearMixedCache();
            target->clearMixedSnapshotState();
            target->session().replaceRawInputForTest(input, input.size());
            target->updateCandidates();
            WaitForTestServiceIdle(500);
            // Keep the incremental decoder/lattice warm, but force the timed
            // update to perform the mixed IPC and candidate assembly again.
            target->clearCandidateCache();
            target->clearMixedCache();
            target->clearMixedSnapshotState();
        };
        primeEngine(engine.get());
        PerfSummary summary;
        summary.length = length;
        for (int i = 0; i < iterations; ++i) {
            PerfSample sample;
            sample.length = length;
            sample.iteration = i;
            const HANDLE serviceProcess = service.info.hProcess;
            const HANDLE testProcess = GetCurrentProcess();

            // Keep each measurement independent: an earlier 50 ms client
            // timeout must not be misattributed to the next request as Busy.
            WaitForTestServiceIdle(500);

            const int64_t directCpuSvcBefore = static_cast<int64_t>(
                ProcessCpuMicroseconds(serviceProcess));
            const int64_t directCpuTestBefore = static_cast<int64_t>(
                ProcessCpuMicroseconds(testProcess));
            const int64_t directStart = NowMicroseconds();
            const MixedPinyinReply directReply = client.queryMixedPinyin(input);
            sample.directIpcUs = NowMicroseconds() - directStart;
            sample.directCpuServiceUs = static_cast<int64_t>(
                ProcessCpuMicroseconds(serviceProcess)) - directCpuSvcBefore;
            sample.directCpuTestUs = static_cast<int64_t>(
                ProcessCpuMicroseconds(testProcess)) - directCpuTestBefore;
            sample.directSearchUs = static_cast<int64_t>(directReply.search_elapsed_us);
            sample.directIpcCount = directReply.ipc_sent ? 1u : 0u;
            sample.directIpcBytes = directReply.ipc_sent
                ? static_cast<uint32_t>(sizeof(IpcHeader) + sizeof(IpcMixedRequest) +
                                        input.size() + 1 + directReply.response_bytes)
                : 0u;
            sample.directStates = directReply.states_expanded;
            sample.directBeamPruned = directReply.beam_pruned;
            sample.directCandidates = static_cast<uint32_t>(directReply.candidates.size());
            sample.directStatus = static_cast<uint32_t>(directReply.status);
            sample.directFlags = directReply.flags;
            sample.directTransport = static_cast<uint32_t>(directReply.transport);
            sample.directError = directReply.error_code;
            sample.directTimeout = (directReply.transport == MixedQueryTransport::Timeout);

            engine->clearCandidateCache();
            engine->clearMixedCache();
            engine->clearMixedSnapshotState();
            engine->session().replaceRawInputForTest(input, input.size());
            const uint64_t mixedBefore = engine->m_dict.mixedRequestsSent();
            const uint64_t timeoutsBefore = engine->m_mixedQueryTimeouts;
            const int64_t e2eCpuSvcBefore = static_cast<int64_t>(
                ProcessCpuMicroseconds(serviceProcess));
            const int64_t e2eCpuTestBefore = static_cast<int64_t>(
                ProcessCpuMicroseconds(testProcess));
            const int64_t e2eStart = NowMicroseconds();
            engine->updateCandidates();
            sample.e2eUs = NowMicroseconds() - e2eStart;
            sample.e2eCpuServiceUs = static_cast<int64_t>(
                ProcessCpuMicroseconds(serviceProcess)) - e2eCpuSvcBefore;
            sample.e2eCpuTestUs = static_cast<int64_t>(
                ProcessCpuMicroseconds(testProcess)) - e2eCpuTestBefore;
            sample.e2eIpcCount = static_cast<uint32_t>(
                engine->m_dict.mixedRequestsSent() - mixedBefore);
            sample.e2eDispatched = sample.e2eIpcCount != 0;
            sample.e2eTimeout = engine->m_mixedQueryTimeouts > timeoutsBefore;
            sample.e2eDictReady = engine->m_dict.isReady();
            const MixedPinyinSnapshot& snapshot = engine->m_lastMixedSnapshot;
            if (snapshot.valid) {
                sample.e2eStatus = static_cast<uint32_t>(snapshot.reply.status);
                sample.e2eFlags = snapshot.reply.flags;
                sample.e2eTransport = static_cast<uint32_t>(snapshot.reply.transport);
                sample.e2eError = snapshot.reply.error_code;
                sample.e2eSearchUs = snapshot.reply.search_elapsed_us;
                sample.e2eStates = snapshot.reply.states_expanded;
                sample.e2eBeamPruned = snapshot.reply.beam_pruned;
                sample.e2eCandidates = static_cast<uint32_t>(engine->m_candidates.size());
                if (sample.e2eIpcCount != 0) {
                    sample.e2eIpcBytes = static_cast<uint32_t>(
                        sizeof(IpcHeader) + sizeof(IpcMixedRequest) + input.size() + 1 +
                        snapshot.reply.response_bytes);
                }
            } else {
                sample.e2eCandidates = static_cast<uint32_t>(engine->m_candidates.size());
            }

            const ProcessMemory serviceMemory = ReadProcessMemory(serviceProcess);
            const ProcessMemory testMemory = ReadProcessMemory(testProcess);
            sample.serviceWorkingSet = serviceMemory.working_set;
            sample.servicePrivate = serviceMemory.private_bytes;
            sample.testWorkingSet = testMemory.working_set;
            sample.testPrivate = testMemory.private_bytes;
            sample.serviceAlive =
                WaitForSingleObject(serviceProcess, 0) != WAIT_OBJECT_0;
            WaitForTestServiceIdle(500);
            if (!sample.e2eDictReady || sample.e2eTimeout ||
                sample.e2eUs >= static_cast<int64_t>(IPC_QUERY_TIMEOUT_MS) * 1000) {
                engine = makeEngine();
                primeEngine(engine.get());
            }
            AddPerfSample(&summary, sample);

            std::fprintf(rawFile,
                "%s,%d,%d,%lld,%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%d,"
                "%lld,%lld,%lld,%lld,%llu,%llu,%llu,%llu,%d\n",
                profile.c_str(), length, i,
                static_cast<long long>(sample.directIpcUs),
                static_cast<long long>(sample.directSearchUs),
                sample.directIpcBytes, sample.directIpcCount,
                sample.directStates, sample.directBeamPruned, sample.directCandidates,
                sample.directStatus, sample.directFlags, sample.directTransport,
                sample.directError, sample.directTimeout ? 1 : 0,
                static_cast<long long>(sample.e2eUs), sample.e2eIpcCount,
                sample.e2eSearchUs, sample.e2eIpcBytes, sample.e2eStates,
                sample.e2eBeamPruned, sample.e2eCandidates, sample.e2eStatus,
                sample.e2eFlags, sample.e2eTransport, sample.e2eError,
                sample.e2eDispatched ? 1 : 0,
                sample.e2eTimeout ? 1 : 0,
                sample.e2eDictReady ? 1 : 0,
                static_cast<long long>(sample.directCpuServiceUs),
                static_cast<long long>(sample.e2eCpuServiceUs),
                static_cast<long long>(sample.directCpuTestUs),
                static_cast<long long>(sample.e2eCpuTestUs),
                static_cast<unsigned long long>(sample.serviceWorkingSet),
                static_cast<unsigned long long>(sample.servicePrivate),
                static_cast<unsigned long long>(sample.testWorkingSet),
                static_cast<unsigned long long>(sample.testPrivate),
                sample.serviceAlive ? 1 : 0);
        }
        LOG("PERF profile=%s len=%d e2e_p50=%.1f e2e_p95=%.1f ipc_p50=%.1f ipc_p95=%.1f "
            "search_p50=%.1f search_p95=%.1f complete=%u partial=%u deferred=%u timeouts=%u\n",
            profile.c_str(), length,
            Percentile(summary.e2e, 50), Percentile(summary.e2e, 95),
            Percentile(summary.ipc, 50), Percentile(summary.ipc, 95),
            Percentile(summary.search, 50), Percentile(summary.search, 95),
            summary.complete, summary.partial, summary.deferred, summary.timeoutCount);
        summaries.push_back(std::move(summary));
    }
    std::fclose(rawFile);

    std::fprintf(summaryFile,
        "profile,length,iterations,p50_e2e_us,p95_e2e_us,p99_e2e_us,max_e2e_us,"
        "p50_ipc_us,p95_ipc_us,p99_ipc_us,max_ipc_us,p50_search_us,p95_search_us,"
        "p99_search_us,max_search_us,avg_direct_cpu_service_us,avg_e2e_cpu_service_us,"
        "avg_direct_cpu_test_us,avg_e2e_cpu_test_us,max_service_ws_bytes,"
        "max_service_private_bytes,max_dll_ws_bytes,max_dll_private_bytes,"
        "ipc_count_total,e2e_mixed_ipc_total,avg_ipc_bytes,max_ipc_bytes,"
        "avg_states,avg_beam_pruned,avg_candidates,avg_e2e_states,avg_e2e_beam_pruned,"
        "avg_e2e_candidates,complete,partial,deferred,other,e2e_complete,e2e_partial,"
        "e2e_deferred,e2e_other,timeouts,e2e_timeouts,e2e_dispatched\n");
    for (const PerfSummary& summary : summaries) {
        const double n = summary.iterations > 0
            ? static_cast<double>(summary.iterations) : 1.0;
        std::fprintf(summaryFile,
            "%s,%d,%d,%.1f,%.1f,%.1f,%lld,%.1f,%.1f,%.1f,%lld,%.1f,%.1f,%.1f,%lld,"
            "%.1f,%.1f,%.1f,%.1f,%llu,%llu,%llu,%llu,%llu,%llu,%.1f,%u,%.2f,%.2f,"
            "%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
            profile.c_str(), summary.length, summary.iterations,
            Percentile(summary.e2e, 50), Percentile(summary.e2e, 95),
            Percentile(summary.e2e, 99), Maximum(summary.e2e),
            Percentile(summary.ipc, 50), Percentile(summary.ipc, 95),
            Percentile(summary.ipc, 99), Maximum(summary.ipc),
            Percentile(summary.search, 50), Percentile(summary.search, 95),
            Percentile(summary.search, 99), Maximum(summary.search),
            static_cast<double>(SumVector(summary.directCpuService)) / n,
            static_cast<double>(SumVector(summary.e2eCpuService)) / n,
            static_cast<double>(SumVector(summary.directCpuTest)) / n,
            static_cast<double>(SumVector(summary.e2eCpuTest)) / n,
            static_cast<unsigned long long>(summary.maxServiceWs),
            static_cast<unsigned long long>(summary.maxServicePrivate),
            static_cast<unsigned long long>(summary.maxTestWs),
            static_cast<unsigned long long>(summary.maxTestPrivate),
            static_cast<unsigned long long>(summary.ipcTotal),
            static_cast<unsigned long long>(summary.e2eIpcTotal),
            static_cast<double>(summary.ipcBytesTotal) / n,
            summary.maxIpcBytes,
            static_cast<double>(summary.statesTotal) / n,
            static_cast<double>(summary.beamTotal) / n,
            static_cast<double>(summary.candidatesTotal) / n,
            static_cast<double>(summary.e2eStatesTotal) / n,
            static_cast<double>(summary.e2eBeamTotal) / n,
            static_cast<double>(summary.e2eCandidatesTotal) / n,
            summary.complete, summary.partial, summary.deferred, summary.other,
            summary.e2eComplete, summary.e2ePartial, summary.e2eDeferred,
            summary.e2eOther, summary.timeoutCount, summary.e2eTimeoutCount,
            summary.e2eDispatched);
    }
    std::fclose(summaryFile);
    client.shutdown();
    service.Stop();
    LOG("T6 performance benchmark passed\n");
    return true;
}


struct QualityLearnedEntry {
    std::string canonical_key;
    std::string word;
    int weight = 0;
};

struct QualityCase {
    int case_id = 0;
    std::string groups;
    std::string input;
    std::vector<std::string> targets;
    std::vector<std::string> forbidden;
    std::vector<QualityLearnedEntry> learned;
    std::string note;
};

struct QualityRank {
    int best_rank = -1;
    bool top1 = false;
    bool top3 = false;
    bool top5 = false;
    bool top10 = false;
    bool top48 = false;
    double precision_at_5 = 0.0;
};

QualityRank EvaluateQualityRank(const std::vector<std::string>& texts,
                                const std::vector<std::string>& targets) {
    QualityRank out;
    std::unordered_set<std::string> targetSet(targets.begin(), targets.end());
    for (size_t i = 0; i < texts.size(); ++i) {
        if (targetSet.count(texts[i]) != 0) {
            out.best_rank = static_cast<int>(i);
            break;
        }
    }
    out.top1 = out.best_rank == 0;
    out.top3 = out.best_rank >= 0 && out.best_rank < 3;
    out.top5 = out.best_rank >= 0 && out.best_rank < 5;
    out.top10 = out.best_rank >= 0 && out.best_rank < 10;
    out.top48 = out.best_rank >= 0 && out.best_rank < 48;
    const size_t topCount = (std::min)(static_cast<size_t>(5), texts.size());
    std::unordered_set<std::string> seen;
    size_t relevant = 0;
    for (size_t i = 0; i < topCount; ++i) {
        if (!seen.insert(texts[i]).second) continue;
        if (targetSet.count(texts[i]) != 0) ++relevant;
    }
    out.precision_at_5 = topCount
        ? static_cast<double>(relevant) / static_cast<double>(topCount) : 0.0;
    return out;
}

std::string JoinStrings(const std::vector<std::string>& values, const char* sep) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i > 0) out += sep;
        out += values[i];
    }
    return out;
}

std::vector<std::string> SplitGroups(const std::string& groups) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= groups.size(); ++i) {
        if (i != groups.size() && groups[i] != '|') continue;
        if (i > start) out.push_back(groups.substr(start, i - start));
        start = i + 1;
    }
    return out;
}

std::vector<QualityCase> BuildQualityCases() {
    std::vector<QualityCase> cases;
    auto add = [&](const char* groups, const char* input,
                   std::vector<std::string> targets,
                   std::vector<QualityLearnedEntry> learned = {},
                   const char* note = "") {
        QualityCase item;
        item.case_id = static_cast<int>(cases.size());
        item.groups = groups;
        item.input = input;
        item.targets = std::move(targets);
        item.learned = std::move(learned);
        item.note = note;
        cases.push_back(std::move(item));
    };

    // A. Full pinyin.
    add("full", "xianzai", {"现在"}, {}, "full core");
    add("full", "woxiang", {"我想"}, {}, "full core");
    add("full", "jintian", {"今天"}, {}, "full core");
    add("full", "mingtian", {"明天"}, {}, "full core");
    add("full|zh_ch_sh", "zhongguo", {"中国"}, {}, "full zh");
    add("full", "nihaoma", {"你好吗"}, {}, "full core");

    // B. Mixed pinyin.
    add("mixed|core", "xianz", {"现在"}, {}, "mixed core");
    add("mixed|core", "xzai", {"现在"}, {}, "mixed core");
    add("mixed|core", "mingt", {"明天"}, {}, "mixed core");
    add("mixed|core", "meiy", {"没有"}, {}, "mixed core");
    add("mixed", "mingtwoxiangchi", {"明天我想吃"}, {}, "mixed");
    add("mixed|core", "xianzwobzd", {"现在我不知道"}, {}, "mixed core");
    add("mixed|long|core", "mingtwoxiangchimian", {"明天我想吃面"}, {}, "mixed long core");
    add("mixed|long|core", "zuotianmeiyxiayu", {"昨天没有下雨"}, {}, "mixed long core");
    add("mixed|long", "laowangwsmxihuanlai", {"老王为什么喜欢来"}, {}, "mixed long core");
    add("mixed|zh_ch_sh", "zhongg", {"中国"}, {}, "mixed zh");
    add("mixed|zh_ch_sh", "chif", {"吃饭"}, {}, "mixed ch");
    add("mixed|zh_ch_sh", "shangh", {"上海"}, {}, "mixed sh");

    // C. Initials.
    add("initials|core", "xz", {"现在"}, {}, "initials core");
    add("initials|ambiguous|core", "mtian", {"明天"}, {}, "mtian intent 明天; 每天 is legitimate alternate");
    add("initials|ambiguous", "mt", {"明天", "每天"}, {}, "mt ambiguity allowed set");
    add("initials|zh_ch_sh", "zg", {"中国"}, {}, "initials zh");
    add("initials", "jtz", {"今天在"}, {}, "initials");
    add("initials|zh_ch_sh", "cf", {"吃饭"}, {}, "initials ch");
    add("initials|zh_ch_sh", "sh", {"上海"}, {}, "initials sh");

    // D. Long input.
    add("long", "wozuotianjiugennishuole", {"我昨天就跟你说了"}, {}, "long");
    add("long|core", "wojintianzhongwubuxiangchidaoxiaomianle",
        {"我今天中午不想吃刀削面了"}, {}, "long quality focus");
    add("long", "woxiangquzhongguo", {"我想去中国"}, {}, "long");

    // E/F. Explicit apostrophe boundaries.
    add("explicit_boundary", "xi'an", {"西安"}, {}, "explicit boundary");
    add("explicit_boundary", "chang'an", {"长安"}, {}, "explicit boundary");
    add("explicit_boundary", "xi'anren", {"西安人"}, {}, "explicit boundary");

    // G. Ambiguity.
    add("ambiguous", "fangan", {"方案", "反感"}, {}, "two valid segmentations");
    add("ambiguous", "wojt", {"我今天", "我见他"}, {}, "valid ambiguity");
    add("ambiguous", "jtzg", {"今天这个", "今天中国", "今天在个"}, {}, "valid ambiguity");
    add("ambiguous", "se", {"色", "瑟", "涩"}, {}, "single syllable ambiguity");
    add("ambiguous", "xian", {"先", "现", "显", "线", "险", "仙", "咸", "鲜", "限", "闲"},
        {}, "common single-character readings");
    add("ambiguous", "sd", {"是的"}, {}, "high ambiguity initial input");

    // H. Learned user words. These entries are intentionally injected in memory.
    add("learned", "xzai", {"现测", "现查"}, {
        {"xianzai", "现测", 1000}, {"xianzai", "现查", 2000}},
        "M4 multiple learned words");
    add("learned", "xianz", {"现载"}, {
        {"xianzai", "现载", 5000}},
        "M4 learned word");
    add("learned", "xzai", {"现在"}, {
        {"xianzai", "现在", 5000}},
        "learned/system duplicate");
    {
        QualityCase item;
        item.case_id = static_cast<int>(cases.size());
        item.groups = "learned";
        item.input = "xzai";
        item.forbidden = {"没有"};
        item.learned = {{"meiyou", "没有", 9999}};
        item.note = "unrelated learned word must not appear";
        cases.push_back(std::move(item));
    }
    return cases;
}

struct QualityAggregate {
    uint64_t total = 0;
    uint64_t top1 = 0;
    uint64_t top3 = 0;
    uint64_t top5 = 0;
    uint64_t top10 = 0;
    uint64_t top48 = 0;
    double rrSum = 0.0;
    double p5Sum = 0.0;
    uint64_t invalid = 0;
    uint64_t duplicates = 0;
    uint64_t candidates = 0;
    std::vector<int64_t> elapsed;
};

void AccumulateQuality(QualityAggregate* agg,
                       const QualityRank& rank,
                       int64_t elapsedUs,
                       size_t candidates,
                       size_t invalid,
                       size_t duplicates) {
    ++agg->total;
    if (rank.top1) ++agg->top1;
    if (rank.top3) ++agg->top3;
    if (rank.top5) ++agg->top5;
    if (rank.top10) ++agg->top10;
    if (rank.top48) ++agg->top48;
    if (rank.best_rank >= 0 && rank.best_rank < 48) {
        agg->rrSum += 1.0 / static_cast<double>(rank.best_rank + 1);
    }
    agg->p5Sum += rank.precision_at_5;
    agg->invalid += invalid;
    agg->duplicates += duplicates;
    agg->candidates += candidates;
    agg->elapsed.push_back(elapsedUs);
}

void WriteQualitySummary(FILE* file,
                         const char* layer,
                         const std::unordered_map<std::string, QualityAggregate>& byGroup) {
    const char* order[] = {"all", "core", "full", "mixed", "initials", "long",
                           "zh_ch_sh", "explicit_boundary", "ambiguous", "learned"};
    for (const char* group : order) {
        const auto it = byGroup.find(group);
        if (it == byGroup.end() || it->second.total == 0) continue;
        const QualityAggregate& agg = it->second;
        const double n = static_cast<double>(agg.total);
        const double top1Rate = 100.0 * static_cast<double>(agg.top1) / n;
        const double top3Rate = 100.0 * static_cast<double>(agg.top3) / n;
        const double top5Rate = 100.0 * static_cast<double>(agg.top5) / n;
        const double top10Rate = 100.0 * static_cast<double>(agg.top10) / n;
        const double top48Rate = 100.0 * static_cast<double>(agg.top48) / n;
        std::vector<int64_t> elapsed = agg.elapsed;
        std::fprintf(file,
            "%s,%s,%llu,%llu,%.2f,%llu,%.2f,%llu,%.2f,%llu,%.2f,%llu,%.2f,%.4f,%.4f,"
            "%llu,%.2f,%.4f,%.1f,%.1f,%.1f,%lld\n",
            layer, CsvQuote(group).c_str(),
            static_cast<unsigned long long>(agg.total),
            static_cast<unsigned long long>(agg.top1), top1Rate,
            static_cast<unsigned long long>(agg.top3), top3Rate,
            static_cast<unsigned long long>(agg.top5), top5Rate,
            static_cast<unsigned long long>(agg.top10), top10Rate,
            static_cast<unsigned long long>(agg.top48), top48Rate,
            agg.rrSum / n, agg.p5Sum / n,
            static_cast<unsigned long long>(agg.invalid),
            static_cast<double>(agg.candidates) / n,
            static_cast<double>(agg.duplicates) / n,
            Percentile(elapsed, 50), Percentile(elapsed, 95),
            Percentile(elapsed, 99), static_cast<long long>(Maximum(elapsed)));
    }
}

bool RunQuality(const std::wstring& dictPath, const std::string& outputDir) {
    const std::wstring mixedPath = pinyin_mixed::DeriveMixedSidecarPath(dictPath);
    MappedFile dictMap;
    MappedFile mixedMap;
    if (!dictMap.Open(dictPath) || !mixedMap.Open(mixedPath)) {
        return Fail("quality test cannot map dictionary and sidecar");
    }
    BinaryDictReader dict;
    if (!dict.attach(const_cast<void*>(dictMap.view))) {
        return Fail("quality test cannot attach dictionary");
    }
    pinyin_mixed::MixedIndexReader index;
    std::string attachError;
    if (!index.attach(mixedMap.view, mixedMap.size, dictMap.view, dictMap.size, &attachError)) {
        return Fail(("quality test cannot attach sidecar: " + attachError).c_str());
    }
    pinyin_mixed::MixedMatcher matcher;
    if (!matcher.attach(index, dict, &attachError)) {
        return Fail(("quality test cannot attach matcher: " + attachError).c_str());
    }

    ServiceProcess service;
    if (!service.Start(dictPath)) return Fail("quality test service did not start");
    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;
    PinyinEngine engine;
    engine.m_dict = DictClient(TestEndpoint());
    engine.m_dict.init();
    engine.setSettings(&settings);
    engine.m_mixedPinyinSchedulingEnabled = true;
    engine.m_dict.find("xian");
    if (!engine.m_dict.serviceMetadataKnown() || !engine.m_dict.mixedQuerySupported()) {
        service.Stop();
        return Fail("quality test service did not expose mixed mode");
    }
    {
        engine.session().replaceRawInputForTest("xianz", 5);
        engine.updateCandidates();
        WaitForTestServiceIdle(500);
        engine.clearCandidateCache();
        engine.clearMixedCache();
        engine.clearMixedSnapshotState();
    }

    const std::vector<QualityCase> cases = BuildQualityCases();
    std::string casesPath = outputDir + "\\t6-quality-cases.csv";
    std::string summaryPath = outputDir + "\\t6-quality-summary.csv";
    FILE* caseFile = nullptr;
    FILE* summaryFile = nullptr;
    fopen_s(&caseFile, casesPath.c_str(), "wb");
    fopen_s(&summaryFile, summaryPath.c_str(), "wb");
    if (!caseFile || !summaryFile) {
        if (caseFile) std::fclose(caseFile);
        if (summaryFile) std::fclose(summaryFile);
        service.Stop();
        return Fail("quality test cannot create output files");
    }
    std::fprintf(caseFile,
        "case_id,groups,input,targets,service_rank,service_top1,service_top3,service_top5,"
        "service_top10,service_top48,service_p5,service_invalid,service_status,service_flags,"
        "service_states,service_beam_pruned,service_candidates,service_us,dll_rank,dll_top1,"
        "dll_top3,dll_top5,dll_top10,dll_top48,dll_p5,dll_candidates,dll_duplicates,"
        "dll_invalid_metadata,dll_dispatch,dll_evidence,mixed_status,mixed_flags,dll_us,"
        "service_forbidden_hits,dll_forbidden_hits\n");

    std::unordered_map<std::string, QualityAggregate> serviceByGroup;
    std::unordered_map<std::string, QualityAggregate> dllByGroup;
    std::unordered_map<std::string, std::unordered_set<std::string>> dictionaryCache;
    const pinyin_mixed::MixedSearchOptions serviceOptions;
    for (const QualityCase& item : cases) {
        MixedInput parsed;
        if (!ParseMixedInput(item.input, &parsed)) {
            return Fail("quality case input is invalid");
        }
        const int64_t serviceStart = NowMicroseconds();
        pinyin_mixed::MixedSearchReply reply = matcher.search(parsed, serviceOptions);
        const int64_t serviceUs = NowMicroseconds() - serviceStart;
        std::vector<std::string> serviceTexts;
        serviceTexts.reserve(reply.full_candidates.size());
        for (const pinyin_mixed::MixedCandidateData& candidate : reply.full_candidates) {
            serviceTexts.push_back(candidate.text);
        }
        const QualityRank serviceRank = EvaluateQualityRank(serviceTexts, item.targets);
        const size_t serviceInvalid = ValidateReplyCandidates(parsed, reply, dict, dictionaryCache);

        WaitForTestServiceIdle(1000);
        engine.clearCandidateCache();
        engine.clearMixedCache();
        engine.clearMixedSnapshotState();
        if (!engine.m_userDict.empty() || !item.learned.empty()) {
            engine.m_userDict.clear();
            ++engine.m_userDictEpoch;
        }
        for (const QualityLearnedEntry& learned : item.learned) {
            engine.m_userDict[learned.canonical_key].push_back(
                {learned.word, learned.weight});
        }
        if (!item.learned.empty()) ++engine.m_userDictEpoch;
        engine.session().replaceRawInputForTest(
            item.input, item.input.size());
        const uint64_t requestsBefore = engine.m_dict.mixedRequestsSent();
        const int64_t dllStart = NowMicroseconds();
        engine.updateCandidates();
        const int64_t dllUs = NowMicroseconds() - dllStart;
        WaitForTestServiceIdle(500);
        const bool dispatched = engine.m_dict.mixedRequestsSent() > requestsBefore;

        std::vector<std::string> dllTexts;
        dllTexts.reserve(engine.m_candidates.size());
        std::unordered_set<std::string> seenTexts;
        size_t duplicates = 0;
        size_t invalidMetadata = 0;
        for (const CandidateMeta& candidate : engine.m_candidates) {
            dllTexts.push_back(candidate.text);
            if (!seenTexts.insert(candidate.text).second) ++duplicates;
            if (candidate.source == CandidateSource::Mixed) {
                if (candidate.canonical_key.empty() ||
                    candidate.canonical_syllables.empty() ||
                    !candidate.consumed_raw.valid ||
                    candidate.consumed_raw.end == 0 ||
                    candidate.consumed_raw.end > engine.session().rawInput().size() ||
                    candidate.consumed_syllable.end == 0) {
                    ++invalidMetadata;
                }
            }
        }
        const QualityRank dllRank = EvaluateQualityRank(dllTexts, item.targets);
        auto countForbidden = [](const std::vector<std::string>& texts,
                                 const std::vector<std::string>& forbidden) {
            if (forbidden.empty()) return size_t{0};
            std::unordered_set<std::string> denied(forbidden.begin(), forbidden.end());
            std::unordered_set<std::string> seen;
            size_t hits = 0;
            for (const std::string& text : texts) {
                if (denied.count(text) != 0 && seen.insert(text).second) ++hits;
            }
            return hits;
        };
        const size_t serviceForbidden = countForbidden(serviceTexts, item.forbidden);
        const size_t dllForbidden = countForbidden(dllTexts, item.forbidden);

        std::fprintf(caseFile,
            "%d,%s,%s,%s,%d,%d,%d,%d,%d,%d,%.4f,%zu,%u,%u,%llu,%llu,%zu,%lld,"
            "%d,%d,%d,%d,%d,%d,%.4f,%zu,%zu,%zu,%u,%u,%u,%u,%lld,%zu,%zu\n",
            item.case_id, CsvQuote(item.groups).c_str(), CsvQuote(item.input).c_str(),
            CsvQuote(JoinStrings(item.targets, "|")).c_str(),
            serviceRank.best_rank, serviceRank.top1 ? 1 : 0,
            serviceRank.top3 ? 1 : 0, serviceRank.top5 ? 1 : 0,
            serviceRank.top10 ? 1 : 0, serviceRank.top48 ? 1 : 0,
            serviceRank.precision_at_5, serviceInvalid,
            static_cast<uint32_t>(reply.status), reply.flags,
            static_cast<unsigned long long>(reply.states_expanded),
            static_cast<unsigned long long>(reply.beam_pruned),
            serviceTexts.size(), static_cast<long long>(serviceUs),
            dllRank.best_rank, dllRank.top1 ? 1 : 0,
            dllRank.top3 ? 1 : 0, dllRank.top5 ? 1 : 0,
            dllRank.top10 ? 1 : 0, dllRank.top48 ? 1 : 0,
            dllRank.precision_at_5, dllTexts.size(), duplicates, invalidMetadata,
            dispatched ? 1u : 0u,
            static_cast<uint32_t>(engine.m_lastLegacyEvidence.kind),
            static_cast<uint32_t>(engine.m_lastMixedSnapshot.reply.status),
            engine.m_lastMixedSnapshot.reply.flags,
            static_cast<long long>(dllUs), serviceForbidden, dllForbidden);

        if (!item.targets.empty()) {
            const std::vector<std::string> groups = SplitGroups(item.groups);
            for (const std::string& group : groups) {
                AccumulateQuality(&serviceByGroup[group], serviceRank, serviceUs,
                                  reply.full_candidates.size() + reply.prefix_candidates.size(),
                                  serviceInvalid, 0);
                AccumulateQuality(&dllByGroup[group], dllRank, dllUs,
                                  dllTexts.size(), invalidMetadata, duplicates);
            }
            AccumulateQuality(&serviceByGroup["all"], serviceRank, serviceUs,
                              reply.full_candidates.size() + reply.prefix_candidates.size(),
                              serviceInvalid, 0);
            AccumulateQuality(&dllByGroup["all"], dllRank, dllUs,
                              dllTexts.size(), invalidMetadata, duplicates);
        } else if (!item.forbidden.empty()) {
            LOG("QUALITY_NEGATIVE input=%s service_forbidden=%zu dll_forbidden=%zu\n",
                item.input.c_str(), serviceForbidden, dllForbidden);
        }
    }
    std::fclose(caseFile);
    std::fprintf(summaryFile,
        "layer,group,total,top1_found,top1_rate_pct,top3_found,top3_rate_pct,"
        "top5_found,top5_rate_pct,top10_found,top10_rate_pct,top48_found,top48_rate_pct,"
        "mrr_at_48,precision_at_5,invalid_matches,avg_candidates,avg_duplicates,"
        "p50_us,p95_us,p99_us,max_us\n");
    WriteQualitySummary(summaryFile, "service_matcher", serviceByGroup);
    WriteQualitySummary(summaryFile, "dll_final", dllByGroup);
    std::fclose(summaryFile);

    for (const char* group : {"all", "core", "full", "mixed", "initials", "long",
                              "zh_ch_sh", "explicit_boundary", "ambiguous", "learned"}) {
        std::vector<int64_t> serviceElapsed;
        std::vector<int64_t> dllElapsed;
        auto sit = serviceByGroup.find(group);
        auto dit = dllByGroup.find(group);
        if (sit == serviceByGroup.end() || dit == dllByGroup.end()) continue;
        serviceElapsed = sit->second.elapsed;
        dllElapsed = dit->second.elapsed;
        LOG("QUALITY group=%s cases=%llu service_top1=%.2f%% top5=%.2f%% top48=%.2f%% dll_top1=%.2f%% top5=%.2f%% top48=%.2f%% dll_p95=%.1f\n",
            group,
            static_cast<unsigned long long>(sit->second.total),
            100.0 * static_cast<double>(sit->second.top1) / static_cast<double>(sit->second.total),
            100.0 * static_cast<double>(sit->second.top5) / static_cast<double>(sit->second.total),
            100.0 * static_cast<double>(sit->second.top48) / static_cast<double>(sit->second.total),
            100.0 * static_cast<double>(dit->second.top1) / static_cast<double>(dit->second.total),
            100.0 * static_cast<double>(dit->second.top5) / static_cast<double>(dit->second.total),
            100.0 * static_cast<double>(dit->second.top48) / static_cast<double>(dit->second.total),
            Percentile(dllElapsed, 95));
    }
    service.Stop();
    return true;
}

bool RunEngineProbe(const std::wstring& dictPath, const std::string& raw,
                    bool disableMixed = false) {
    ServiceProcess service;
    if (!service.Start(dictPath)) return Fail("engine probe service did not start");
    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.candidateCount = 5;
    PinyinEngine engine;
    engine.m_dict = DictClient(TestEndpoint());
    engine.m_dict.init();
    engine.setSettings(&settings);
    engine.m_mixedPinyinSchedulingEnabled = !disableMixed;
    engine.m_dict.find("xian");
    WaitForTestServiceIdle(500);
    engine.session().replaceRawInputForTest(raw, raw.size());
    const int64_t start = NowMicroseconds();
    engine.updateCandidates();
    const int64_t elapsed = NowMicroseconds() - start;
    WaitForTestServiceIdle(500);
    LOG("ENGINE_PROBE raw=%s us=%lld legacy=%u dispatch=%u mixed_status=%u mixed_flags=%u requested=%llu candidates=%zu\n",
        raw.c_str(), static_cast<long long>(elapsed),
        static_cast<uint32_t>(engine.m_lastLegacyEvidence.kind),
        static_cast<uint32_t>(engine.m_lastMixedDispatchState),
        static_cast<uint32_t>(engine.m_lastMixedSnapshot.reply.status),
        engine.m_lastMixedSnapshot.reply.flags,
        static_cast<unsigned long long>(engine.m_dict.mixedRequestsSent()),
        engine.m_candidates.size());
    for (size_t i = 0; i < engine.m_lastMixedSnapshot.reply.candidates.size() && i < 12; ++i) {
        const MixedPinyinCandidate& c = engine.m_lastMixedSnapshot.reply.candidates[i];
        LOG("SNAP %zu text=%s kind=%u tokens=%u freq=%d raw_end=%u\n",
            i, c.word.c_str(), static_cast<uint32_t>(c.kind), c.token_count,
            c.frequency, c.raw_end);
    }
    for (size_t i = 0; i < engine.m_candidates.size() && i < 48; ++i) {
        const CandidateMeta& c = engine.m_candidates[i];
        LOG("DLL %zu text=%s source=%u kind=%u tokens=%d score=%.3f sys=%lld user=%lld raw_end=%zu rank=%u canonical=%s\n",
            i, c.text.c_str(), static_cast<uint32_t>(c.source),
            static_cast<uint32_t>(c.match_kind), c.score.token_count,
            c.score.total_score,
            static_cast<long long>(c.score.system_frequency),
            static_cast<long long>(c.score.user_frequency),
            c.consumed_raw.end, c.mixed_source_rank, c.canonical_syllables.c_str());
    }
    service.Stop();
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 4 && std::string(argv[1]) == "--quality") {
        const std::wstring dictPath = WidenArg(argv[2]);
        const std::string outputDir = argv[3];
        return RunQuality(dictPath, outputDir) ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--engine-probe") {
        const std::wstring dictPath = WidenArg(argv[2]);
        const std::string raw = argc >= 4 ? argv[3] : "xianz";
        const bool disableMixed = argc >= 5 && std::string(argv[4]) == "legacy";
        return RunEngineProbe(dictPath, raw, disableMixed) ? 0 : 1;
    }
    if (argc >= 4 && std::string(argv[1]) == "--perf") {
        const std::wstring dictPath = WidenArg(argv[2]);
        const std::string outputDir = argv[3];
        const int iterations = argc >= 5 ? std::atoi(argv[4]) : 100;
        const std::string profile = argc >= 6 ? argv[5] : "fixed-seed";
        return RunPerf(dictPath, outputDir, iterations, profile) ? 0 : 1;
    }
    if (argc >= 3 && std::string(argv[1]) == "--probe") {
        const std::wstring dictPath = WidenArg(argv[2]);
        const std::string raw = argc >= 4 ? argv[3] : "xianz";
        const std::string profile = argc >= 5 ? argv[4] : "current";
        return ProbeSingleCase(dictPath, raw, profile) ? 0 : 1;
    }
    if (argc < 4 || std::string(argv[1]) != "--recall") {
        std::fprintf(stderr,
            "Usage: test_mixed_t6 --recall <dict.bin> <output_dir> [seed] [count]\n"
            "       test_mixed_t6 --recall <dict.bin> <output_dir> [seed] [count] [profile] [kind]\n"
            "       test_mixed_t6 --perf <dict.bin> <output_dir> [iterations] [profile]\n"
            "       test_mixed_t6 --probe <dict.bin> <raw> [profile]\n"
            "       test_mixed_t6 --quality <dict.bin> <output_dir>\n"
            "       test_mixed_t6 --engine-probe <dict.bin> <raw>\n");
        return 1;
    }
    const std::wstring dictPath = WidenArg(argv[2]);
    const std::string outputDir = argv[3];
    const uint64_t seed = argc >= 5 ? std::strtoull(argv[4], nullptr, 10) : 20261217ull;
    const size_t count = argc >= 6 ? static_cast<size_t>(std::strtoull(argv[5], nullptr, 10))
                                   : 300u;
    const std::string profile = argc >= 7 ? argv[6] : "current";
    const std::string kindFilter = argc >= 8 ? argv[7] : "";
    if (!RunRecall(dictPath, outputDir, seed, count, profile, kindFilter)) {
        std::fprintf(stderr, "T6 recall benchmark failed\n");
        return 1;
    }
    LOG("T6 recall benchmark passed\n");
    return 0;
}
