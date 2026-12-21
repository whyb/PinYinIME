// test/test_prefix_tsv.cpp — Parallel exhaustive prefix-candidate smoke test
//
// Reads a TSV whose second column is pinyin and first column is an optional
// expected word, expands each normalized pinyin into all one-letter prefixes,
// deduplicates the global prefix set with std::set, and verifies every unique
// prefix through the real PinyinEngine against isolated production dictionary
// service processes.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../dll/dict_client.h"
#include "../dll/ipc_client.h"
#include "../dll/pinyin_engine.h"
#include "../shared/ipc_protocol.h"
#include "../shared/pinyin_settings.h"
#include "../shared/runtime_paths.h"

namespace {

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;

constexpr int kMaxPrefixTestRetries = 5;
constexpr size_t kMarkdownFailureLimit = 200;
constexpr size_t kCandidatePreviewLimit = 12;

struct Options {
    std::wstring tsv_path;
    std::wstring dict_path;
    std::wstring service_exe;
    std::wstring report_dir;
    unsigned threads = 0;
    size_t limit_pinyin = 0;
    bool skip_expected = false;
};

struct PinyinRecord {
    std::string normalized;
    std::string original;
    std::vector<std::string> expected_words;
};

struct InputStats {
    std::uint64_t lines_total = 0;
    std::uint64_t rows_valid = 0;
    std::uint64_t rows_invalid = 0;
    std::vector<std::string> invalid_rows;
};

struct PrefixPlan {
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint16_t> lengths;
    std::uint64_t unique_prefixes = 0;
};

struct PrefixFailure {
    std::string prefix;
    std::uint32_t source_pinyin_index = 0;
    std::uint32_t stage_length = 0;
};

struct InfraFailure {
    std::string prefix;
    std::uint32_t source_pinyin_index = 0;
    std::uint32_t stage_length = 0;
    int attempts = 0;
};

struct ExpectedMiss {
    std::string normalized_pinyin;
    std::string original_pinyin;
    std::string expected_word;
    size_t candidate_count = 0;
    std::string candidates_preview;
};

struct WorkerResult {
    std::vector<PrefixFailure> prefix_failures;
    std::vector<InfraFailure> infra_failures;
    std::vector<ExpectedMiss> expected_misses;
    std::uint64_t prefixes_verified = 0;
    std::uint64_t expectations_total = 0;
    std::uint64_t expectations_hit = 0;
};

struct ChildService {
    PROCESS_INFORMATION process = {};
    std::wstring tag;
    std::wstring log_path;
    bool started = false;

    ChildService() = default;
    ChildService(const ChildService&) = delete;
    ChildService& operator=(const ChildService&) = delete;

    ~ChildService() {
        Stop();
    }

    bool Running() const {
        return started && process.hProcess &&
               WaitForSingleObject(process.hProcess, 0) != WAIT_OBJECT_0;
    }

    void Stop() {
        if (!started) return;
        if (process.hProcess && Running()) {
            TerminateProcess(process.hProcess, 137);
            WaitForSingleObject(process.hProcess, 2000);
        }
        if (process.hThread) CloseHandle(process.hThread);
        if (process.hProcess) CloseHandle(process.hProcess);
        process = {};
        started = false;
    }
};

std::uint64_t NowMilliseconds() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<Milliseconds>(
            Clock::now().time_since_epoch()).count());
}

std::wstring ExecutableDirectory() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length + 1 < buffer.size()) {
            std::wstring path(buffer.data(), length);
            const size_t slash = path.find_last_of(L"\\/");
            return slash == std::wstring::npos
                ? std::wstring()
                : path.substr(0, slash + 1);
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring QuoteCommandArg(const std::wstring& value) {
    std::wstring result = L"\"";
    for (wchar_t ch : value) {
        if (ch == L'"') result.push_back(L'\\');
        result.push_back(ch);
    }
    result.push_back(L'"');
    return result;
}

bool EnsureDirectoryTree(const std::wstring& path) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path), ec);
    if (!ec) return true;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string Utf8(const std::wstring& value) {
    return pinyin_paths::Utf8FromWide(value);
}

std::string SanitizeTsvField(std::string value) {
    for (char& ch : value) {
        if (ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
    }
    return value;
}

std::string JoinStrings(const std::vector<std::string>& values,
                        const char* separator) {
    std::string result;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0) result += separator;
        result += values[i];
    }
    return result;
}

std::wstring CurrentDirectory() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetCurrentDirectoryW(
            static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) return {};
        if (length + 1 < buffer.size()) {
            return std::wstring(buffer.data(), length);
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    return pinyin_paths::JoinPath(left, right);
}

IpcEndpoint EndpointForTag(const std::wstring& tag) {
    const std::wstring globalPrefix = L"Global\\PinyinIME_" + tag + L"_";
    const std::wstring localPrefix = L"Local\\PinyinIME_" + tag + L"_";
    IpcEndpoint ep;
    ep.mapping = globalPrefix + L"IpcChannel";
    ep.query_event = globalPrefix + L"EvtQuery";
    ep.reply_event = globalPrefix + L"EvtReply";
    ep.mutex = globalPrefix + L"IpcMutex";
    ep.ready_event = globalPrefix + L"ServiceReady";
    ep.fallback_mapping = localPrefix + L"IpcChannel";
    ep.fallback_query_event = localPrefix + L"EvtQuery";
    ep.fallback_reply_event = localPrefix + L"EvtReply";
    ep.fallback_mutex = localPrefix + L"IpcMutex";
    ep.fallback_ready_event = localPrefix + L"ServiceReady";
    return ep;
}

void PrintUsage() {
    std::wprintf(
        L"Usage: test_prefix_tsv.exe --tsv <file.tsv> --dict <dict.bin> "
        L"--report-dir <dir> [options]\n"
        L"  --service-exe <path>   test_real_dict_service.exe "
        L"(default: sibling executable)\n"
        L"  --threads <n>          worker/service count "
        L"(default: hardware concurrency)\n"
        L"  --limit-pinyin <n>     only use the first n unique pinyin records\n"
        L"  --skip-expected        skip optional first-column expectation checks\n");
}

bool ParseOptions(int argc, wchar_t** argv, Options* out, std::string* error) {
    if (!out) return false;
    out->service_exe = JoinPath(ExecutableDirectory(), L"test_real_dict_service.exe");
    out->report_dir = JoinPath(CurrentDirectory(), L"build\\prefix-tsv-report");
    out->threads = std::thread::hardware_concurrency();
    if (out->threads == 0) out->threads = 4;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        auto need_value = [&](std::wstring* value) -> bool {
            if (i + 1 >= argc) {
                *error = "missing value for " + Utf8(arg);
                return false;
            }
            *value = argv[++i];
            return true;
        };
        if (arg == L"--help" || arg == L"-h") {
            PrintUsage();
            std::exit(0);
        } else if (arg == L"--tsv") {
            if (!need_value(&out->tsv_path)) return false;
        } else if (arg == L"--dict") {
            if (!need_value(&out->dict_path)) return false;
        } else if (arg == L"--service-exe") {
            if (!need_value(&out->service_exe)) return false;
        } else if (arg == L"--report-dir") {
            if (!need_value(&out->report_dir)) return false;
        } else if (arg == L"--threads") {
            std::wstring value;
            if (!need_value(&value)) return false;
            wchar_t* end = nullptr;
            const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
            if (!end || *end != L'\0' || parsed == 0 || parsed > 256) {
                *error = "invalid --threads value";
                return false;
            }
            out->threads = static_cast<unsigned>(parsed);
        } else if (arg == L"--limit-pinyin") {
            std::wstring value;
            if (!need_value(&value)) return false;
            wchar_t* end = nullptr;
            const unsigned long long parsed = std::wcstoull(value.c_str(), &end, 10);
            if (!end || *end != L'\0' || parsed == 0) {
                *error = "invalid --limit-pinyin value";
                return false;
            }
            out->limit_pinyin = static_cast<size_t>(parsed);
        } else if (arg == L"--skip-expected") {
            out->skip_expected = true;
        } else {
            *error = "unknown argument: " + Utf8(arg);
            return false;
        }
    }

    if (out->tsv_path.empty() || out->dict_path.empty() ||
        out->service_exe.empty() || out->report_dir.empty()) {
        *error = "--tsv, --dict and --report-dir are required";
        return false;
    }
    return true;
}

bool FileExists(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::string NormalizePinyin(const std::string& raw, bool* valid) {
    std::string normalized;
    normalized.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
        if (ch >= 'a' && ch <= 'z') {
            normalized.push_back(static_cast<char>(ch));
        } else if (ch >= 'A' && ch <= 'Z') {
            normalized.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            *valid = false;
            return {};
        }
    }
    *valid = !normalized.empty();
    return normalized;
}

bool LoadTsv(const std::wstring& path,
             std::vector<PinyinRecord>* records,
             std::unordered_map<std::string, std::uint32_t>* pinyin_index,
             InputStats* stats,
             std::string* error) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input.is_open()) {
        *error = "cannot open TSV: " + Utf8(path);
        return false;
    }

    records->clear();
    pinyin_index->clear();
    records->reserve(450000);
    pinyin_index->reserve(500000);

    std::string line;
    bool first_line = true;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first_line) {
            first_line = false;
            std::string header = line;
            if (header.size() >= 3 &&
                static_cast<unsigned char>(header[0]) == 0xEF &&
                static_cast<unsigned char>(header[1]) == 0xBB &&
                static_cast<unsigned char>(header[2]) == 0xBF) {
                header.erase(0, 3);
            }
            const size_t tab = header.find('\t');
            if (tab != std::string::npos &&
                header.substr(0, tab) == "word") {
                continue;
            }
        }
        ++stats->lines_total;

        const size_t first_tab = line.find('\t');
        const size_t second_tab = first_tab == std::string::npos
            ? std::string::npos
            : line.find('\t', first_tab + 1);
        if (first_tab == std::string::npos) {
            ++stats->rows_invalid;
            stats->invalid_rows.push_back(line);
            continue;
        }
        const std::string word = line.substr(0, first_tab);
        const std::string raw_pinyin = line.substr(
            first_tab + 1,
            second_tab == std::string::npos
                ? std::string::npos
                : second_tab - first_tab - 1);

        bool valid = false;
        const std::string normalized = NormalizePinyin(raw_pinyin, &valid);
        if (!valid || word.empty() || normalized.empty() ||
            normalized.size() >= IPC_MAX_INPUT_LEN) {
            ++stats->rows_invalid;
            stats->invalid_rows.push_back(line);
            continue;
        }

        ++stats->rows_valid;
        auto found = pinyin_index->find(normalized);
        if (found == pinyin_index->end()) {
            const std::uint32_t index = static_cast<std::uint32_t>(records->size());
            (*pinyin_index)[normalized] = index;
            PinyinRecord record;
            record.normalized = normalized;
            record.original = raw_pinyin;
            record.expected_words.push_back(word);
            records->push_back(std::move(record));
        } else {
            (*records)[found->second].expected_words.push_back(word);
        }
    }

    for (PinyinRecord& record : *records) {
        std::sort(record.expected_words.begin(), record.expected_words.end());
        record.expected_words.erase(
            std::unique(record.expected_words.begin(), record.expected_words.end()),
            record.expected_words.end());
    }
    return true;
}

bool BuildPrefixPlan(const std::vector<PinyinRecord>& records,
                     PrefixPlan* plan,
                     std::string* error) {
    plan->offsets.clear();
    plan->lengths.clear();
    plan->offsets.reserve(records.size() + 1);
    plan->offsets.push_back(0);

    // This is the required global std::set deduplication: each prefix is
    // assigned to the first pinyin record that reaches it.
    std::set<std::string> unique_prefixes;
    std::string prefix;
    for (size_t record_index = 0; record_index < records.size(); ++record_index) {
        const std::string& normalized = records[record_index].normalized;
        prefix.clear();
        prefix.reserve(normalized.size());
        for (size_t i = 0; i < normalized.size(); ++i) {
            prefix.push_back(normalized[i]);
            if (unique_prefixes.insert(prefix).second) {
                plan->lengths.push_back(static_cast<std::uint16_t>(i + 1));
            }
        }
        plan->offsets.push_back(static_cast<std::uint32_t>(plan->lengths.size()));
    }
    plan->unique_prefixes = static_cast<std::uint64_t>(unique_prefixes.size());
    if (plan->lengths.size() != unique_prefixes.size()) {
        *error = "internal prefix-plan size mismatch";
        return false;
    }
    std::set<std::string>().swap(unique_prefixes);
    return true;
}

bool StartServiceProcess(ChildService* child,
                         const std::wstring& service_exe,
                         const std::wstring& dict_path,
                         const std::wstring& program_data,
                         const std::wstring& tag,
                         const std::wstring& log_path,
                         DWORD* last_error) {
    if (!EnsureDirectoryTree(program_data)) {
        *last_error = GetLastError();
        return false;
    }
    EnsureDirectoryTree(std::filesystem::path(log_path).parent_path().wstring());

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE log_handle = CreateFileW(
        log_path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log_handle == INVALID_HANDLE_VALUE) {
        *last_error = GetLastError();
        return false;
    }
    HANDLE nul_handle = CreateFileW(
        L"NUL", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul_handle == INVALID_HANDLE_VALUE) {
        *last_error = GetLastError();
        CloseHandle(log_handle);
        return false;
    }

    const std::wstring command =
        QuoteCommandArg(service_exe) +
        L" --dict " + QuoteCommandArg(dict_path) +
        L" --test-ipc-tag " + tag;
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = nul_handle;
    startup.hStdOutput = log_handle;
    startup.hStdError = log_handle;

    const DWORD old_length = GetEnvironmentVariableW(L"ProgramData", nullptr, 0);
    std::wstring old_program_data(old_length > 0 ? old_length : 0, L'\0');
    if (old_length > 0) {
        GetEnvironmentVariableW(L"ProgramData", old_program_data.data(), old_length);
        old_program_data.resize(old_length - 1);
    }
    SetEnvironmentVariableW(L"ProgramData", program_data.c_str());
    PROCESS_INFORMATION created = {};
    const BOOL ok = CreateProcessW(
        nullptr, mutable_command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &created);
    const DWORD create_error = ok ? ERROR_SUCCESS : GetLastError();
    if (old_length > 0) {
        SetEnvironmentVariableW(L"ProgramData", old_program_data.c_str());
    } else {
        SetEnvironmentVariableW(L"ProgramData", nullptr);
    }

    CloseHandle(nul_handle);
    CloseHandle(log_handle);
    if (!ok) {
        *last_error = create_error;
        return false;
    }

    child->process = created;
    child->tag = tag;
    child->log_path = log_path;
    child->started = true;
    return true;
}

std::string TailFileUtf8(const std::wstring& path, size_t max_bytes) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input.is_open()) return {};
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length <= 0) return {};
    const std::streamoff start = std::max<std::streamoff>(
        0, length - static_cast<std::streamoff>(max_bytes));
    input.seekg(start, std::ios::beg);
    std::string data(static_cast<size_t>(length - start), '\0');
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<size_t>(input.gcount()));
    return data;
}

bool WaitServicesReady(std::vector<ChildService>* services,
                       const std::vector<IpcEndpoint>& endpoints,
                       DWORD timeout_ms,
                       std::wstring* failed_log,
                       DWORD* failed_exit_code) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        bool all_ready = true;
        for (size_t i = 0; i < services->size(); ++i) {
            if (IpcClient::isServiceReady(endpoints[i])) continue;
            all_ready = false;
            if (!(*services)[i].Running()) {
                DWORD exit_code = 0;
                GetExitCodeProcess((*services)[i].process.hProcess, &exit_code);
                *failed_log = (*services)[i].log_path;
                *failed_exit_code = exit_code;
                return false;
            }
        }
        if (all_ready) return true;
        if (GetTickCount64() >= deadline) {
            for (const ChildService& service : *services) {
                if (!IpcClient::isServiceReady(EndpointForTag(service.tag))) {
                    *failed_log = service.log_path;
                    break;
                }
            }
            *failed_exit_code = ERROR_TIMEOUT;
            return false;
        }
        Sleep(20);
    }
}

std::string BuildCandidatePreview(
    const std::vector<CandidateMeta>& candidates,
    size_t limit) {
    std::vector<std::string> preview;
    preview.reserve(std::min(limit, candidates.size()));
    for (size_t i = 0; i < candidates.size() && i < limit; ++i) {
        preview.push_back(SanitizeTsvField(candidates[i].text));
    }
    return JoinStrings(preview, " | ");
}

bool RunPrefixUpdateWithRetry(PinyinEngine* engine, int* attempts_used) {
    for (int attempt = 1; attempt <= kMaxPrefixTestRetries; ++attempt) {
        engine->updateCandidates();
        if (engine->m_dictQueriesSucceeded &&
            !engine->legacyQueryBlockedByMixed()) {
            *attempts_used = attempt;
            return true;
        }
        if (attempt < kMaxPrefixTestRetries) {
            Sleep(static_cast<DWORD>(10 * attempt));
        }
    }
    *attempts_used = kMaxPrefixTestRetries;
    return false;
}

void WorkerMain(
    size_t worker_index,
    const IpcEndpoint& endpoint,
    const Options& options,
    const std::vector<PinyinRecord>& records,
    const std::unordered_map<std::string, std::uint32_t>& pinyin_index,
    const PrefixPlan& plan,
    std::atomic<size_t>* next_chain,
    WorkerResult* result) {
    PinyinSettings settings;
    settings.inputMode = InputMode::FullPinyin;
    settings.conversion = ChineseConversion::None;
    settings.mixedChineseEnglishInput = false;
    settings.fuzzyZ_Zh = false;
    settings.fuzzyC_Ch = false;
    settings.fuzzyS_Sh = false;
    settings.fuzzyN_L = false;
    settings.fuzzyF_H = false;
    settings.fuzzyR_L = false;
    settings.fuzzyAn_Ang = false;
    settings.fuzzyEn_Eng = false;
    settings.fuzzyIn_Ing = false;
    settings.fuzzyHuang_Wang = false;
    settings.enableVMode = false;
    settings.smartCandidateEmoji = false;
    settings.smartCandidateOthers = false;
    settings.candidateCount = 5;

    PinyinEngine engine;
    engine.m_dict = DictClient(endpoint);
    engine.m_dict.init();
    engine.setSettings(&settings);

    (void)worker_index;
    for (;;) {
        const size_t chain = next_chain->fetch_add(1, std::memory_order_relaxed);
        if (chain >= records.size()) break;
        const std::uint32_t begin = plan.offsets[chain];
        const std::uint32_t end = plan.offsets[chain + 1];
        if (begin == end) continue;

        const PinyinRecord& source = records[chain];
        engine.session().clear();
        engine.updateCandidates();
        engine.m_incrementalDecoder.reset();

        // Type this pinyin one letter at a time. Duplicate prefixes still
        // advance the engine state (as real keyboard input does), but only the
        // first occurrence tracked by std::set is asserted and reported.
        std::string prefix;
        prefix.reserve(source.normalized.size());
        std::uint32_t claim_offset = begin;
        for (size_t pos = 0; pos < source.normalized.size(); ++pos) {
            const char ch = source.normalized[pos];
            if (!engine.session().insert(ch)) {
                prefix.push_back(ch);
                result->infra_failures.push_back({
                    prefix,
                    static_cast<std::uint32_t>(chain),
                    static_cast<std::uint32_t>(pos + 1),
                    0});
                break;
            }
            prefix.push_back(ch);

            int attempts = 0;
            if (!RunPrefixUpdateWithRetry(&engine, &attempts)) {
                result->infra_failures.push_back({
                    prefix,
                    static_cast<std::uint32_t>(chain),
                    static_cast<std::uint32_t>(pos + 1),
                    attempts});
                break;
            }

            if (claim_offset >= end ||
                plan.lengths[claim_offset] != pos + 1) {
                continue;
            }
            ++claim_offset;
            ++result->prefixes_verified;
            if (engine.m_candidates.empty()) {
                result->prefix_failures.push_back({
                    prefix,
                    static_cast<std::uint32_t>(chain),
                    static_cast<std::uint32_t>(pos + 1)});
            }

            if (options.skip_expected) continue;
            auto full_pinyin = pinyin_index.find(prefix);
            if (full_pinyin == pinyin_index.end()) continue;
            const PinyinRecord& expected_record = records[full_pinyin->second];
            for (const std::string& expected : expected_record.expected_words) {
                ++result->expectations_total;
                bool hit = false;
                for (const CandidateMeta& candidate : engine.m_candidates) {
                    if (candidate.text.find(expected) != std::string::npos) {
                        hit = true;
                        break;
                    }
                }
                if (hit) {
                    ++result->expectations_hit;
                } else {
                    result->expected_misses.push_back({
                        expected_record.normalized,
                        expected_record.original,
                        expected,
                        engine.m_candidates.size(),
                        BuildCandidatePreview(
                            engine.m_candidates, kCandidatePreviewLimit)});
                }
            }
        }
    }

    engine.shutdown();
}

std::string JsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 16);
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buffer[8] = {};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                out += buffer;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

bool WriteTextFile(const std::wstring& path, const std::string& content) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output.is_open()) return false;
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    return output.good();
}

bool WriteInvalidRows(const std::wstring& path,
                      const InputStats& stats) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output.is_open()) return false;
    output << "line\n";
    for (const std::string& line : stats.invalid_rows) {
        output << SanitizeTsvField(line) << '\n';
    }
    return output.good();
}

bool WritePrefixFailures(const std::wstring& path,
                         const std::vector<PrefixFailure>& failures,
                         const std::vector<PinyinRecord>& records) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output.is_open()) return false;
    output << "failed_prefix\tstage_length\tnormalized_pinyin\toriginal_pinyin\t"
              "expected_words\tcandidate_count\n";
    for (const PrefixFailure& failure : failures) {
        const PinyinRecord& source = records[failure.source_pinyin_index];
        output << SanitizeTsvField(failure.prefix) << '\t'
               << failure.stage_length << '\t'
               << SanitizeTsvField(source.normalized) << '\t'
               << SanitizeTsvField(source.original) << '\t'
               << SanitizeTsvField(JoinStrings(source.expected_words, " | ")) << '\t'
               << 0 << '\n';
    }
    return output.good();
}

bool WriteInfraFailures(const std::wstring& path,
                        const std::vector<InfraFailure>& failures,
                        const std::vector<PinyinRecord>& records) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output.is_open()) return false;
    output << "prefix\tstage_length\tnormalized_pinyin\toriginal_pinyin\tattempts\n";
    for (const InfraFailure& failure : failures) {
        const PinyinRecord& source = records[failure.source_pinyin_index];
        output << SanitizeTsvField(failure.prefix) << '\t'
               << failure.stage_length << '\t'
               << SanitizeTsvField(source.normalized) << '\t'
               << SanitizeTsvField(source.original) << '\t'
               << failure.attempts << '\n';
    }
    return output.good();
}

bool WriteExpectedMisses(const std::wstring& path,
                         const std::vector<ExpectedMiss>& misses) {
    std::ofstream output(std::filesystem::path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output.is_open()) return false;
    output << "normalized_pinyin\toriginal_pinyin\texpected_word\t"
              "candidate_count\tcandidates_sample\n";
    for (const ExpectedMiss& miss : misses) {
        output << SanitizeTsvField(miss.normalized_pinyin) << '\t'
               << SanitizeTsvField(miss.original_pinyin) << '\t'
               << SanitizeTsvField(miss.expected_word) << '\t'
               << miss.candidate_count << '\t'
               << SanitizeTsvField(miss.candidates_preview) << '\n';
    }
    return output.good();
}

std::string BuildMarkdownReport(
    const Options& options,
    const InputStats& input_stats,
    const std::vector<PinyinRecord>& records,
    const PrefixPlan& plan,
    size_t tested_chains,
    size_t worker_count,
    std::uint64_t prefixes_verified,
    std::uint64_t elapsed_ms,
    const std::vector<PrefixFailure>& failures,
    const std::vector<InfraFailure>& infra_failures,
    std::uint64_t expectations_total,
    std::uint64_t expectations_hit,
    const std::vector<ExpectedMiss>& expected_misses) {
    const std::uint64_t expected_misses_count =
        expectations_total >= expectations_hit
            ? expectations_total - expectations_hit
            : 0;
    std::string md;
    md += "# Pinyin 逐前缀候选测试报告\n\n";
    md += "- 输入 TSV: `" + Utf8(options.tsv_path) + "`\n";
    md += "- 字典文件: `" + Utf8(options.dict_path) + "`\n";
    md += "- 真实引擎服务: `" + Utf8(options.service_exe) + "`\n";
    md += "- 并发 worker / 服务实例: " + std::to_string(worker_count) + "\n";
    md += "- 配置: 全拼、关闭 V 模式、关闭模糊音、关闭中英混合、关闭用户词典、关闭智能 emoji/others 装饰\n";
    md += "- 测试方式: 对每个包含至少一个新前缀的拼音链，从空输入开始逐字母输入并在每键后更新真实引擎；`std::set` 全局去重，重复前缀仍推进引擎状态但只断言/报告第一次出现\n";
    md += "- 候选判定: 检查 `PinyinEngine::m_candidates` 完整候选池（最多 48 项，不是只看第一页）\n";
    md += "- 耗时: " + std::to_string(elapsed_ms) + " ms\n\n";

    md += "## 汇总\n\n";
    md += "| 项目 | 数值 |\n|---|---:|\n";
    md += "| TSV 有效行 | " + std::to_string(input_stats.rows_valid) + " |\n";
    md += "| TSV 无效行 | " + std::to_string(input_stats.rows_invalid) + " |\n";
    md += "| 去重后完整拼音数 | " + std::to_string(records.size()) + " |\n";
    md += "| std::set 去重后唯一前缀数 | " + std::to_string(plan.unique_prefixes) + " |\n";
    md += "| 实际验证前缀数 | " + std::to_string(prefixes_verified) + " |\n";
    md += "| 空候选失败数 | " + std::to_string(failures.size()) + " |\n";
    md += "| 基础设施/超时未验证数 | " + std::to_string(infra_failures.size()) + " |\n";
    md += "| 可选期望词检查总数 | " + std::to_string(expectations_total) + " |\n";
    md += "| 期望词命中数 | " + std::to_string(expectations_hit) + " |\n";
    md += "| 期望词未命中数（不判失败） | " + std::to_string(expected_misses_count) + " |\n\n";

    md += "## 必测项：空候选失败\n\n";
    if (failures.empty()) {
        md += "没有发现任何唯一前缀阶段出现 0 个候选。\n\n";
    } else {
        md += "完整列表见 `empty_prefix_failures.tsv`。\n\n";
        md += "| prefix | stage_length | normalized_pinyin | expected_words |\n";
        md += "|---|---:|---|---|\n";
        const size_t shown = std::min(failures.size(), kMarkdownFailureLimit);
        for (size_t i = 0; i < shown; ++i) {
            const PrefixFailure& failure = failures[i];
            const PinyinRecord& source = records[failure.source_pinyin_index];
            md += "| `" + SanitizeTsvField(failure.prefix) + "` | " +
                  std::to_string(failure.stage_length) + " | `" +
                  SanitizeTsvField(source.normalized) + "` | " +
                  SanitizeTsvField(JoinStrings(source.expected_words, " | ")) + " |\n";
        }
        if (failures.size() > shown) {
            md += "\n仅展示前 " + std::to_string(shown) +
                  " 条，完整结果请查看 TSV。\n";
        }
        md += "\n";
    }

    md += "## 期望词检查（不强制）\n\n";
    if (options.skip_expected) {
        md += "本次运行通过 `--skip-expected` 跳过了期望词检查。\n\n";
    } else if (expected_misses.empty()) {
        md += "所有唯一拼音的期望词均能在完整候选池中按子串匹配到。\n\n";
    } else {
        md += "未命中项完整列表见 `expected_word_misses.tsv`（这些项不作为失败条件）。\n\n";
    }

    md += "## 测试集构成\n\n";
    md += "- 参与调度的非空前缀链数: " + std::to_string(tested_chains) + "\n";
    md += "- 唯一完整拼音记录数: " + std::to_string(records.size()) + "\n";
    return md;
}

bool WriteSummaryJson(
    const std::wstring& path,
    const Options& options,
    const InputStats& input_stats,
    const std::vector<PinyinRecord>& records,
    const PrefixPlan& plan,
    std::uint64_t prefixes_verified,
    std::uint64_t elapsed_ms,
    size_t failures,
    size_t infra_failures,
    std::uint64_t expectations_total,
    std::uint64_t expectations_hit,
    size_t expected_misses) {
    std::string json = "{\n";
    auto field = [&](const char* name, const std::string& value, bool comma) {
        json += std::string("  \"") + name + "\": " + value +
                (comma ? ",\n" : "\n");
    };
    field("input_tsv", "\"" + JsonEscape(Utf8(options.tsv_path)) + "\"", true);
    field("dict_bin", "\"" + JsonEscape(Utf8(options.dict_path)) + "\"", true);
    field("service_exe", "\"" + JsonEscape(Utf8(options.service_exe)) + "\"", true);
    field("threads", std::to_string(options.threads), true);
    field("rows_valid", std::to_string(input_stats.rows_valid), true);
    field("rows_invalid", std::to_string(input_stats.rows_invalid), true);
    field("unique_pinyin", std::to_string(records.size()), true);
    field("unique_prefixes", std::to_string(plan.unique_prefixes), true);
    field("prefixes_verified", std::to_string(prefixes_verified), true);
    field("empty_candidate_failures", std::to_string(failures), true);
    field("infra_failures", std::to_string(infra_failures), true);
    field("expectations_total", std::to_string(expectations_total), true);
    field("expectations_hit", std::to_string(expectations_hit), true);
    field("expectations_missed", std::to_string(expected_misses), true);
    field("elapsed_ms", std::to_string(elapsed_ms), false);
    json += "}\n";
    return WriteTextFile(path, json);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    Options options;
    std::string error;
    if (!ParseOptions(argc, argv, &options, &error)) {
        std::fprintf(stderr, "ERROR: %s\n\n", error.c_str());
        PrintUsage();
        return 2;
    }
    if (!FileExists(options.tsv_path)) {
        std::fprintf(stderr, "ERROR: TSV not found: %s\n",
                     Utf8(options.tsv_path).c_str());
        return 2;
    }
    if (!FileExists(options.dict_path)) {
        std::fprintf(stderr, "ERROR: dict.bin not found: %s\n",
                     Utf8(options.dict_path).c_str());
        return 2;
    }
    if (!FileExists(options.service_exe)) {
        std::fprintf(stderr, "ERROR: test_real_dict_service.exe not found: %s\n",
                     Utf8(options.service_exe).c_str());
        return 2;
    }
    if (!EnsureDirectoryTree(options.report_dir)) {
        std::fprintf(stderr, "ERROR: cannot create report dir: %s\n",
                     Utf8(options.report_dir).c_str());
        return 2;
    }

    const std::uint64_t started_ms = NowMilliseconds();
    std::vector<PinyinRecord> records;
    std::unordered_map<std::string, std::uint32_t> pinyin_index;
    InputStats input_stats;
    if (!LoadTsv(options.tsv_path, &records, &pinyin_index,
                 &input_stats, &error)) {
        std::fprintf(stderr, "ERROR: %s\n", error.c_str());
        return 2;
    }
    if (options.limit_pinyin > 0 && records.size() > options.limit_pinyin) {
        records.resize(options.limit_pinyin);
        pinyin_index.clear();
        for (size_t i = 0; i < records.size(); ++i) {
            pinyin_index[records[i].normalized] = static_cast<std::uint32_t>(i);
        }
    }

    PrefixPlan plan;
    if (!BuildPrefixPlan(records, &plan, &error)) {
        std::fprintf(stderr, "ERROR: %s\n", error.c_str());
        return 2;
    }

    size_t chain_count = 0;
    for (size_t i = 0; i < records.size(); ++i) {
        if (plan.offsets[i] != plan.offsets[i + 1]) ++chain_count;
    }
    if (chain_count == 0) {
        std::fprintf(stderr, "ERROR: no test prefixes generated\n");
        return 2;
    }

    const unsigned worker_count = std::max(1u, options.threads);
    std::vector<ChildService> services(worker_count);
    std::vector<IpcEndpoint> endpoints;
    endpoints.reserve(worker_count);
    const std::wstring tag_prefix =
        L"T14_" + std::to_wstring(GetCurrentProcessId()) + L"_";

    for (unsigned i = 0; i < worker_count; ++i) {
        const std::wstring tag = tag_prefix + std::to_wstring(i);
        const std::wstring data_root = JoinPath(
            options.report_dir, L"programdata_" + std::to_wstring(i));
        const std::wstring log_path = JoinPath(
            options.report_dir, L"service_" + std::to_wstring(i) + L".log");
        DWORD create_error = ERROR_SUCCESS;
        if (!StartServiceProcess(
                &services[i], options.service_exe, options.dict_path,
                data_root, tag, log_path, &create_error)) {
            std::fprintf(stderr,
                         "ERROR: failed to start service worker %u (err=%lu, log=%s)\n",
                         i, create_error, Utf8(log_path).c_str());
            return 2;
        }
        endpoints.push_back(EndpointForTag(tag));
    }

    std::wstring failed_log;
    DWORD failed_exit_code = 0;
    if (!WaitServicesReady(
            &services, endpoints, 30000, &failed_log, &failed_exit_code)) {
        std::fprintf(stderr,
                     "ERROR: service failed to become ready (exit=%lu, log=%s)\n",
                     failed_exit_code, Utf8(failed_log).c_str());
        const std::string tail = TailFileUtf8(failed_log, 4000);
        if (!tail.empty()) {
            std::fprintf(stderr, "%s\n", tail.c_str());
        }
        return 2;
    }

    std::vector<WorkerResult> worker_results(worker_count);
    std::atomic<size_t> next_chain{0};
    std::vector<std::thread> threads;
    threads.reserve(worker_count);
    for (unsigned i = 0; i < worker_count; ++i) {
        threads.emplace_back([&, i]() {
            WorkerMain(i, endpoints[i], options, records, pinyin_index,
                       plan, &next_chain, &worker_results[i]);
        });
    }
    for (std::thread& thread : threads) thread.join();

    for (ChildService& service : services) service.Stop();

    WorkerResult merged;
    for (WorkerResult& local : worker_results) {
        merged.prefixes_verified += local.prefixes_verified;
        merged.expectations_total += local.expectations_total;
        merged.expectations_hit += local.expectations_hit;
        merged.prefix_failures.insert(
            merged.prefix_failures.end(),
            std::make_move_iterator(local.prefix_failures.begin()),
            std::make_move_iterator(local.prefix_failures.end()));
        merged.infra_failures.insert(
            merged.infra_failures.end(),
            std::make_move_iterator(local.infra_failures.begin()),
            std::make_move_iterator(local.infra_failures.end()));
        merged.expected_misses.insert(
            merged.expected_misses.end(),
            std::make_move_iterator(local.expected_misses.begin()),
            std::make_move_iterator(local.expected_misses.end()));
    }

    std::sort(merged.prefix_failures.begin(), merged.prefix_failures.end(),
              [](const PrefixFailure& left, const PrefixFailure& right) {
                  if (left.prefix != right.prefix) return left.prefix < right.prefix;
                  if (left.source_pinyin_index != right.source_pinyin_index) {
                      return left.source_pinyin_index < right.source_pinyin_index;
                  }
                  return left.stage_length < right.stage_length;
              });
    std::sort(merged.infra_failures.begin(), merged.infra_failures.end(),
              [](const InfraFailure& left, const InfraFailure& right) {
                  if (left.prefix != right.prefix) return left.prefix < right.prefix;
                  return left.source_pinyin_index < right.source_pinyin_index;
              });
    std::sort(merged.expected_misses.begin(), merged.expected_misses.end(),
              [](const ExpectedMiss& left, const ExpectedMiss& right) {
                  if (left.normalized_pinyin != right.normalized_pinyin) {
                      return left.normalized_pinyin < right.normalized_pinyin;
                  }
                  return left.expected_word < right.expected_word;
              });

    const std::uint64_t elapsed_ms = NowMilliseconds() - started_ms;
    const std::wstring failures_path =
        JoinPath(options.report_dir, L"empty_prefix_failures.tsv");
    const std::wstring infra_path =
        JoinPath(options.report_dir, L"infra_failures.tsv");
    const std::wstring misses_path =
        JoinPath(options.report_dir, L"expected_word_misses.tsv");
    const std::wstring invalid_path =
        JoinPath(options.report_dir, L"invalid_rows.tsv");
    const std::wstring json_path =
        JoinPath(options.report_dir, L"summary.json");
    const std::wstring markdown_path =
        JoinPath(options.report_dir, L"report.md");

    bool outputs_ok = true;
    outputs_ok = WritePrefixFailures(
        failures_path, merged.prefix_failures, records) && outputs_ok;
    outputs_ok = WriteInfraFailures(
        infra_path, merged.infra_failures, records) && outputs_ok;
    outputs_ok = WriteExpectedMisses(
        misses_path, merged.expected_misses) && outputs_ok;
    outputs_ok = WriteInvalidRows(invalid_path, input_stats) && outputs_ok;
    outputs_ok = WriteSummaryJson(
        json_path, options, input_stats, records, plan,
        merged.prefixes_verified, elapsed_ms,
        merged.prefix_failures.size(), merged.infra_failures.size(),
        merged.expectations_total, merged.expectations_hit,
        merged.expected_misses.size()) && outputs_ok;
    outputs_ok = WriteTextFile(
        markdown_path,
        BuildMarkdownReport(
            options, input_stats, records, plan, chain_count, worker_count,
            merged.prefixes_verified, elapsed_ms,
            merged.prefix_failures, merged.infra_failures,
            merged.expectations_total, merged.expectations_hit,
            merged.expected_misses)) && outputs_ok;

    std::printf("rows_valid=%llu\n",
                static_cast<unsigned long long>(input_stats.rows_valid));
    std::printf("rows_invalid=%llu\n",
                static_cast<unsigned long long>(input_stats.rows_invalid));
    std::printf("unique_pinyin=%zu\n", records.size());
    std::printf("unique_prefixes=%llu\n",
                static_cast<unsigned long long>(plan.unique_prefixes));
    std::printf("prefixes_verified=%llu\n",
                static_cast<unsigned long long>(merged.prefixes_verified));
    std::printf("empty_candidate_failures=%zu\n",
                merged.prefix_failures.size());
    std::printf("infra_failures=%zu\n",
                merged.infra_failures.size());
    std::printf("expectations_total=%llu\n",
                static_cast<unsigned long long>(merged.expectations_total));
    std::printf("expectations_hit=%llu\n",
                static_cast<unsigned long long>(merged.expectations_hit));
    std::printf("expectations_missed=%zu\n",
                merged.expected_misses.size());
    std::printf("threads=%u\n", worker_count);
    std::printf("elapsed_ms=%llu\n",
                static_cast<unsigned long long>(elapsed_ms));
    std::printf("report=%s\n", Utf8(markdown_path).c_str());
    std::printf("failures_tsv=%s\n", Utf8(failures_path).c_str());

    if (!outputs_ok) {
        std::fprintf(stderr, "ERROR: one or more report files could not be written\n");
        return 2;
    }
    return (merged.prefix_failures.empty() && merged.infra_failures.empty()) ? 0 : 1;
}
