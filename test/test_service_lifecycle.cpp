// test/test_service_lifecycle.cpp — isolated real Service startup and lifecycle regression.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pinyin_version.h"
#include "dll/ipc_client.h"
#include "shared/dictionary_build.h"
#include "shared/dictionary_manifest.h"
#include "shared/ime_ipc.h"
#include "shared/install_state.h"
#include "shared/ipc_protocol.h"
#include "shared/runtime_paths.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* name) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++g_failures;
}

std::wstring ExecutableDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring value(path, length);
    const size_t slash = value.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash + 1);
}

bool EnsureDir(const std::wstring& path) {
    return pinyin_paths::EnsureDirectoryW(path);
}

bool WriteBytes(const std::wstring& path, const std::string& data) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = data.empty() ||
        (WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
         written == data.size());
    CloseHandle(file);
    return ok;
}

uint32_t g_tagSerial = 0;

std::wstring NextTag() {
    return L"T14_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
           std::to_wstring(++g_tagSerial);
}

IpcEndpoint MakeEndpoint(const std::wstring& tag) {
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

std::wstring StopEventName(const std::wstring& tag, bool local) {
    return (local ? L"Local\\PinyinIME_" : L"Global\\PinyinIME_") + tag + L"_EvtStop";
}

bool EventExists(const std::wstring& name) {
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
    if (!h) return false;
    CloseHandle(h);
    return true;
}

bool EventSignaled(const std::wstring& name) {
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
    if (!h) return false;
    const bool signaled = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return signaled;
}

bool MappingExists(const std::wstring& name) {
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (!h) return false;
    CloseHandle(h);
    return true;
}

bool MutexExists(const std::wstring& name) {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
    if (!h) return false;
    CloseHandle(h);
    return true;
}

bool NamespaceObjects(const IpcEndpoint& ep, const std::wstring& tag, bool local,
                      bool requireAll) {
    const std::wstring prefix = local ? L"Local\\PinyinIME_" : L"Global\\PinyinIME_";
    const std::wstring base = prefix + tag + L"_";
    const std::wstring mapping = local ? ep.fallback_mapping : ep.mapping;
    const std::wstring query = local ? ep.fallback_query_event : ep.query_event;
    const std::wstring reply = local ? ep.fallback_reply_event : ep.reply_event;
    const std::wstring mutex = local ? ep.fallback_mutex : ep.mutex;
    const std::wstring ready = local ? ep.fallback_ready_event : ep.ready_event;
    const bool all = MappingExists(mapping) && EventExists(query) && EventExists(reply) &&
                     MutexExists(mutex) && EventExists(ready) &&
                     EventExists(StopEventName(tag, local));
    const bool any = MappingExists(mapping) || EventExists(query) || EventExists(reply) ||
                     MutexExists(mutex) || EventExists(ready) ||
                     EventExists(StopEventName(tag, local));
    return requireAll ? all : !any;
}

bool AnyObjects(const IpcEndpoint& ep, const std::wstring& tag) {
    return !NamespaceObjects(ep, tag, true, false) ||
           !NamespaceObjects(ep, tag, false, false);
}

bool WriteSingleEntryDictionary(const std::wstring& path,
                                const std::string& key,
                                const std::string& word) {
    constexpr int32_t kFrequency = 500;
    std::string keyPool = key;
    keyPool.push_back('\0');
    std::string strPool = word;
    strPool.push_back('\0');
    const uint32_t headerSize = sizeof(DictFileHeader);
    const uint32_t kiOff = headerSize;
    const uint32_t ksOff = kiOff + 4;
    const uint32_t kcOff = ksOff + 4;
    const uint32_t eiOff = kcOff + 4;
    const uint32_t kpOff = eiOff + sizeof(DictFileEntry);
    const uint32_t spOff = kpOff + static_cast<uint32_t>(keyPool.size());
    const uint32_t total = spOff + static_cast<uint32_t>(strPool.size());
    std::vector<uint8_t> bytes(total, 0);
    auto* header = reinterpret_cast<DictFileHeader*>(bytes.data());
    header->magic = DICT_BIN_MAGIC;
    header->version = DICT_BIN_VERSION_V3;
    header->total_file_size = total;
    header->root_base = 1;
    header->entry_count = 1;
    header->string_pool_offset = spOff;
    header->string_pool_size = static_cast<uint32_t>(strPool.size());
    header->base_array_offset = kiOff;
    header->check_array_offset = ksOff;
    header->entry_offset_array_offset = kcOff;
    header->entry_index_offset = eiOff;
    header->reserved[0] = kpOff;
    header->reserved[1] = static_cast<uint32_t>(keyPool.size());
    header->reserved[2] = static_cast<uint32_t>(key.size());
    const uint32_t keyOffset = 0;
    const uint32_t keyStart = 0;
    const uint32_t keyCount = 1;
    std::memcpy(bytes.data() + kiOff, &keyOffset, 4);
    std::memcpy(bytes.data() + ksOff, &keyStart, 4);
    std::memcpy(bytes.data() + kcOff, &keyCount, 4);
    const DictFileEntry entry{0, kFrequency};
    std::memcpy(bytes.data() + eiOff, &entry, sizeof(entry));
    std::memcpy(bytes.data() + kpOff, keyPool.data(), keyPool.size());
    std::memcpy(bytes.data() + spOff, strPool.data(), strPool.size());
    return WriteBytes(path, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

bool ContainsCandidate(const std::vector<std::pair<std::string, int>>& values,
                       const char* word) {
    return std::any_of(values.begin(), values.end(),
        [word](const auto& item) { return item.first == word; });
}

struct Fixture {
    std::wstring scenarioDir;
    std::wstring programData;
    std::wstring dataDir;
    std::wstring generation;
    std::wstring generationDir;
    std::wstring statePath;
    std::wstring installDir;
};

bool PrepareFixture(const std::wstring& fixtureDir, const std::wstring& workRoot,
                    const std::wstring& name, Fixture* out) {
    if (!out) return false;
    out->scenarioDir = pinyin_paths::JoinPath(
        workRoot, name + L"_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                       std::to_wstring(GetTickCount64()));
    out->programData = pinyin_paths::JoinPath(out->scenarioDir, L"ProgramData");
    out->dataDir = pinyin_paths::JoinPath(out->programData, L"PinyinIME");
    out->generation = L"gen_t14";
    out->generationDir = pinyin_paths::JoinPath(
        pinyin_paths::JoinPath(out->dataDir, L"dicts"), out->generation);
    out->statePath = pinyin_paths::JoinPath(out->dataDir, L"install-state.ini");
    out->installDir = pinyin_paths::JoinPath(out->scenarioDir, L"pending_install");
    if (!EnsureDir(out->generationDir) || !EnsureDir(out->installDir)) return false;

    const wchar_t* required[] = {
        L"dict.bin", L"dict_hotwords.bin", L"dict_mixed.bin", L"en_dict.bin",
        L"cn_en.bin", L"cn_en_double_pinyin.bin", L"cn_en_flypy.bin",
        L"cn_en_mspy.bin", L"cn_en_sogou.bin", L"cn_en_abc.bin",
        L"cn_en_jiajia.bin", L"cn_en_ziguang.bin"
    };
    for (const wchar_t* file : required) {
        const std::wstring source = pinyin_paths::JoinPath(fixtureDir, file);
        const std::wstring target = pinyin_paths::JoinPath(out->generationDir, file);
        if (GetFileAttributesW(source.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!CreateHardLinkW(target.c_str(), source.c_str(), nullptr) &&
                !CopyFileW(source.c_str(), target.c_str(), FALSE)) {
                return false;
            }
        } else {
            // Optional dictionaries are represented by non-empty placeholders;
            // the service is expected to treat invalid optional data as absent.
            if (!WriteBytes(target, "placeholder\n")) return false;
        }
    }

    const std::wstring professionalDir = pinyin_paths::JoinPath(
        out->generationDir, L"professional");
    if (!EnsureDir(professionalDir)) return false;
    for (size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
        const ProfessionalDictionaryInfo& info = kProfessionalDictionaries[i];
        const std::wstring target = pinyin_paths::JoinPath(
            professionalDir, info.compiledFileName);
        if (i == 1) {
            if (!WriteSingleEntryDictionary(
                    target, "pinyinzhuanyongci", u8"拼音专用词")) {
                return false;
            }
            continue;
        }
        const std::wstring source = pinyin_paths::JoinPath(fixtureDir, L"dict.bin");
        if (!CreateHardLinkW(target.c_str(), source.c_str(), nullptr) &&
            !CopyFileW(source.c_str(), target.c_str(), FALSE)) {
            return false;
        }
    }

    const std::wstring expectedStamp = PinyinDictionaryVersionStamp(PINYINIME_VERSION);
    std::string manifest;
    std::wstring error;
    if (!pinyin_dict::BuildManifestText(out->generationDir, expectedStamp,
                                        out->generation, &manifest, &error)) {
        std::printf("fixture manifest build failed: %ls\n", error.c_str());
        return false;
    }
    if (!pinyin_dict::WriteTextAtomic(pinyin_dict::ManifestPath(out->dataDir),
                                      manifest, &error)) {
        std::printf("fixture manifest write failed: %ls\n", error.c_str());
        return false;
    }
    return true;
}

bool WriteRepairState(const Fixture& fx) {
    install_state::Record record;
    record.state = install_state::State::RepairRequired;
    record.version = "0.0.9";
    record.install_dir = pinyin_paths::Utf8FromWide(fx.installDir);
    record.detail = "t14 repair required";
    std::wstring error;
    return install_state::Save(record, fx.statePath, &error);
}

bool WritePendingState(const Fixture& fx, bool corrupt_file) {
    const std::wstring pendingFile = pinyin_paths::JoinPath(fx.installDir, L"pending.bin");
    if (!WriteBytes(pendingFile, "pending-good\n")) return false;
    install_state::PendingFile fingerprint;
    std::wstring error;
    if (!install_state::ComputeFileFingerprint(pendingFile, &fingerprint, &error)) {
        return false;
    }
    fingerprint.relative_path = "pending.bin";
    if (corrupt_file) {
        if (!WriteBytes(pendingFile, "pending-bad\n")) return false;
    }
    install_state::Record record;
    record.state = install_state::State::PendingReboot;
    record.version = "0.0.9";
    record.install_dir = pinyin_paths::Utf8FromWide(fx.installDir);
    record.detail = "t14 pending reboot";
    record.pending_files.push_back(fingerprint);
    return install_state::Save(record, fx.statePath, &error);
}

struct ServiceProcess {
    PROCESS_INFORMATION pi = {};
    std::wstring command;
    bool started = false;

    ~ServiceProcess() { Stop(); }

    bool Start(const std::wstring& exe, const std::wstring& tag,
               const std::wstring& programData,
               const std::vector<std::wstring>& flags) {
        Stop();
        command = L"\"" + exe + L"\" --test-ipc-tag " + tag;
        for (const std::wstring& flag : flags) command += L" " + flag;
        std::vector<wchar_t> mutableCommand(command.begin(), command.end());
        mutableCommand.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION created = {};
        DWORD oldLength = GetEnvironmentVariableW(L"ProgramData", nullptr, 0);
        std::wstring oldProgramData(oldLength > 0 ? oldLength : 0, L'\0');
        if (oldLength > 0) {
            GetEnvironmentVariableW(L"ProgramData", oldProgramData.data(), oldLength);
            oldProgramData.resize(oldLength - 1);
        }
        SetEnvironmentVariableW(L"ProgramData", programData.c_str());
        const BOOL createdOk = CreateProcessW(
            nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &created);
        if (oldLength > 0) {
            SetEnvironmentVariableW(L"ProgramData", oldProgramData.c_str());
        } else {
            SetEnvironmentVariableW(L"ProgramData", nullptr);
        }
        if (!createdOk) {
            std::printf("CreateProcessW failed: err=%lu cmd=%ls\n", GetLastError(), command.c_str());
            return false;
        }
        pi = created;
        started = true;
        return true;
    }

    bool running() const {
        return started && pi.hProcess &&
               WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0;
    }

    bool WaitExit(DWORD timeoutMs, DWORD* exitCode) {
        if (!started || !pi.hProcess) return false;
        if (WaitForSingleObject(pi.hProcess, timeoutMs) != WAIT_OBJECT_0) return false;
        if (exitCode) GetExitCodeProcess(pi.hProcess, exitCode);
        return true;
    }

    void CloseHandles() {
        if (pi.hThread) CloseHandle(pi.hThread);
        if (pi.hProcess) CloseHandle(pi.hProcess);
        pi = {};
        started = false;
    }

    void Stop() {
        if (!started) return;
        if (pi.hProcess && WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess, 137);
            WaitForSingleObject(pi.hProcess, 2000);
        }
        CloseHandles();
    }
};

enum class WaitResult { Ready, Exited, Timeout };

WaitResult WaitReadyOrExit(ServiceProcess& process, const IpcEndpoint& ep,
                           DWORD timeoutMs, DWORD* exitCode) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() <= deadline) {
        if (IpcClient::isServiceReady(ep)) return WaitResult::Ready;
        if (!process.running()) {
            if (process.WaitExit(1000, exitCode)) return WaitResult::Exited;
            return WaitResult::Exited;
        }
        Sleep(10);
    }
    return WaitResult::Timeout;
}

bool DetectNamespace(const IpcEndpoint& ep, bool* isLocal) {
    const bool globalReady = EventSignaled(ep.ready_event);
    const bool localReady = EventSignaled(ep.fallback_ready_event);
    if (globalReady == localReady) return false;
    if (isLocal) *isLocal = localReady;
    return true;
}

bool SignalStopAndWait(ServiceProcess& process, const IpcEndpoint& ep,
                       const std::wstring& tag, DWORD* exitCode) {
    bool local = false;
    if (!DetectNamespace(ep, &local)) return false;
    const std::wstring stopName = StopEventName(tag, local);
    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, stopName.c_str());
    if (!stop) return false;
    const bool signaled = SetEvent(stop) != FALSE;
    CloseHandle(stop);
    if (!signaled) return false;
    return process.WaitExit(5000, exitCode);
}

bool RunNormalScenario(const std::wstring& serviceExe, const std::wstring& fixtureDir,
                       const std::wstring& workRoot) {
    Fixture fx;
    if (!PrepareFixture(fixtureDir, workRoot, L"normal", &fx)) return false;
    const std::wstring tag = NextTag();
    const IpcEndpoint ep = MakeEndpoint(tag);
    ServiceProcess process;
    if (!process.Start(serviceExe, tag, fx.programData, {})) return false;
    DWORD exitCode = 0;
    const WaitResult wait = WaitReadyOrExit(process, ep, 5000, &exitCode);
    bool local = false;
    const bool nsDetected = DetectNamespace(ep, &local);
    const bool nsConsistent = nsDetected &&
        NamespaceObjects(ep, tag, local, true) &&
        NamespaceObjects(ep, tag, !local, false);

    IpcClient client(ep);
    const bool connected = client.connect();
    const auto lookup = client.query("xian", IPC_QUERY_MODE_LOOKUP);
    const bool lookupOk = client.lastQuerySucceeded();
    const auto lookupZ = client.query("z", IPC_QUERY_MODE_LOOKUP);
    const bool lookupZOk = client.lastQuerySucceeded() && !lookupZ.empty();
    const auto composeZ = client.query("z", IPC_QUERY_MODE_COMPOSE);
    const bool composeZOk = client.lastQuerySucceeded() && !composeZ.empty();
    const auto composed = client.query("xian", IPC_QUERY_MODE_COMPOSE);
    const bool composeOk = client.lastQuerySucceeded();
    const auto exact = client.query("xian", IPC_QUERY_MODE_EXACT);
    const bool exactOk = client.lastQuerySucceeded();
    const auto professionalOff = client.query(
        "pinyinzhuanyongci", IPC_QUERY_MODE_LOOKUP, false,
        IPC_SCHEME_FULL_PINYIN, {}, 0);
    const auto professionalOn = client.query(
        "pinyinzhuanyongci", IPC_QUERY_MODE_LOOKUP, false,
        IPC_SCHEME_FULL_PINYIN, {}, std::uint64_t{1} << 1);
    const bool professionalOk = client.lastQuerySucceeded() &&
        !ContainsCandidate(professionalOff, u8"拼音专用词") &&
        ContainsCandidate(professionalOn, u8"拼音专用词");
    const MixedPinyinReply mixed = client.queryMixed("xzai", 0, 50);
    const bool mixedOk = mixed.transport == MixedQueryTransport::Ok &&
                         !mixed.candidates.empty();
    client.disconnect();
    const bool stopOk = SignalStopAndWait(process, ep, tag, &exitCode);
    Sleep(100);
    const bool noObjects = !AnyObjects(ep, tag);
    const bool ok = wait == WaitResult::Ready && nsConsistent && connected &&
                    lookupOk && lookupZOk && composeZOk && composeOk &&
                    exactOk && professionalOk && mixedOk && stopOk && exitCode == 0 &&
                    noObjects;
    Check(ok, "normal startup publishes Ready, serves legacy 0/1/2 + mixed 3, and cleans up");
    std::printf("SERVICE_NORMAL\tnamespace=%s\tlookup=%zu\tlookup_z=%zu\t"
                "compose=%zu\tcompose_z=%zu\texact=%zu\tmixed_transport=%u\t"
                "mixed_candidates=%zu\texit=%lu\tno_objects=%d\n",
                local ? "Local" : "Global", lookup.size(), lookupZ.size(),
                composed.size(), composeZ.size(), exact.size(),
                static_cast<unsigned>(mixed.transport), mixed.candidates.size(),
                exitCode, noObjects ? 1 : 0);
    if (wait != WaitResult::Ready) process.Stop();
    return true;
}

bool RunExpectedStartupFailure(const std::wstring& serviceExe,
                               const std::wstring& fixtureDir,
                               const std::wstring& workRoot,
                               const std::wstring& name,
                               const std::vector<std::wstring>& flags,
                               void (*stateSetup)(const Fixture&)) {
    Fixture fx;
    if (!PrepareFixture(fixtureDir, workRoot, name, &fx)) return false;
    if (stateSetup) stateSetup(fx);
    const std::wstring tag = NextTag();
    const IpcEndpoint ep = MakeEndpoint(tag);
    ServiceProcess process;
    if (!process.Start(serviceExe, tag, fx.programData, flags)) return false;
    DWORD exitCode = 0;
    const bool exited = process.WaitExit(5000, &exitCode);
    Sleep(100);
    const bool noObjects = !AnyObjects(ep, tag);
    if (exited) process.CloseHandles(); else process.Stop();
    const bool ok = exited && exitCode == 1 && noObjects;
    Check(ok, "expected startup failure exits 1 without IPC objects");
    std::printf("SERVICE_FAILURE\tname=%ls\texit=%lu\texpected=1\tno_objects=%d\n",
                name.c_str(), exitCode, noObjects ? 1 : 0);
    return true;
}

void SetupRepairRequired(const Fixture& fx) {
    WriteRepairState(fx);
}

void SetupInvalidState(const Fixture& fx) {
    WriteBytes(fx.statePath, "not-a-valid-install-state\n");
}

void SetupPendingApplied(const Fixture& fx) {
    WritePendingState(fx, false);
}

void SetupPendingNotApplied(const Fixture& fx) {
    WritePendingState(fx, true);
}

bool RunPendingAppliedSuccess(const std::wstring& serviceExe,
                              const std::wstring& fixtureDir,
                              const std::wstring& workRoot) {
    Fixture fx;
    if (!PrepareFixture(fixtureDir, workRoot, L"pending_applied", &fx)) return false;
    if (!WritePendingState(fx, false)) return false;
    const std::wstring tag = NextTag();
    const IpcEndpoint ep = MakeEndpoint(tag);
    ServiceProcess process;
    if (!process.Start(serviceExe, tag, fx.programData,
                       {L"--test-skip-pending-rebuild"})) return false;
    DWORD exitCode = 0;
    const WaitResult wait = WaitReadyOrExit(process, ep, 5000, &exitCode);
    const bool finalizedBeforeReady =
        GetFileAttributesW(fx.statePath.c_str()) == INVALID_FILE_ATTRIBUTES;
    IpcClient client(ep);
    const bool connected = client.connect();
    const auto lookup = client.query("xian", IPC_QUERY_MODE_LOOKUP);
    const bool legacyOk = client.lastQuerySucceeded();
    client.disconnect();
    const bool stopOk = SignalStopAndWait(process, ep, tag, &exitCode);
    Sleep(100);
    const bool noObjects = !AnyObjects(ep, tag);
    const bool ok = wait == WaitResult::Ready && finalizedBeforeReady &&
                    connected && legacyOk && stopOk && exitCode == 0 && noObjects;
    Check(ok, "PendingRebootApplied is finalized before Ready is observable");
    if (wait != WaitResult::Ready) process.Stop();
    return true;
}

bool RunLegacyOnlyScenario(const std::wstring& serviceExe,
                           const std::wstring& fixtureDir,
                           const std::wstring& workRoot) {
    Fixture fx;
    if (!PrepareFixture(fixtureDir, workRoot, L"legacy_only", &fx)) return false;
    const std::wstring mixedPath = pinyin_paths::JoinPath(fx.generationDir, L"dict_mixed.bin");
    if (!DeleteFileW(mixedPath.c_str())) return false;
    const std::wstring tag = NextTag();
    const IpcEndpoint ep = MakeEndpoint(tag);
    ServiceProcess process;
    if (!process.Start(serviceExe, tag, fx.programData, {})) return false;
    DWORD exitCode = 0;
    const WaitResult wait = WaitReadyOrExit(process, ep, 5000, &exitCode);
    IpcClient client(ep);
    const bool connected = client.connect();
    const auto lookup = client.query("xian", IPC_QUERY_MODE_LOOKUP);
    const bool legacyOk = client.lastQuerySucceeded();
    const bool mixedSupported = client.mixedQuerySupported();
    const MixedPinyinReply mixed = client.queryMixed("xzai", 0, 50);
    const bool mixedUnavailable = mixed.transport == MixedQueryTransport::Unsupported ||
                                  mixed.transport == MixedQueryTransport::NotProbed;
    client.disconnect();
    const bool stopOk = SignalStopAndWait(process, ep, tag, &exitCode);
    Sleep(100);
    const bool noObjects = !AnyObjects(ep, tag);
    const bool ok = wait == WaitResult::Ready && connected && legacyOk &&
                    !mixedSupported && mixedUnavailable && stopOk &&
                    exitCode == 0 && noObjects;
    Check(ok, "missing sidecar keeps legacy service available and disables mode 3");
    if (wait != WaitResult::Ready) process.Stop();
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring serviceExe = argc >= 2
        ? std::wstring(argv[1])
        : ExecutableDirectory() + L"test_real_dict_service.exe";
    const std::wstring fixtureDir = argc >= 3
        ? std::wstring(argv[2])
        : L"build\\mixed-pinyin\\t1-data\\real1";
    const std::wstring workRoot = argc >= 4
        ? std::wstring(argv[3])
        : std::wstring(temp) + L"pinyinime_t14_lifecycle_" +
          std::to_wstring(GetCurrentProcessId()) + L"_" +
          std::to_wstring(GetTickCount64());
    EnsureDir(workRoot);

    std::printf("service=%ls\nfixture=%ls\nwork_root=%ls\n",
                serviceExe.c_str(), fixtureDir.c_str(), workRoot.c_str());

    auto requireScenario = [](bool completed, const char* label) {
        if (!completed) Check(false, label);
    };
    requireScenario(RunNormalScenario(serviceExe, fixtureDir, workRoot),
                    "normal scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"repair_required", {}, SetupRepairRequired),
                    "repair_required scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"invalid_state", {}, SetupInvalidState),
                    "invalid_state scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"pending_not_applied", {}, SetupPendingNotApplied),
                    "pending_not_applied scenario completed");
    requireScenario(RunPendingAppliedSuccess(serviceExe, fixtureDir, workRoot),
                    "pending_applied scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot,
                                              L"pending_final_check_failure",
                                              {L"--test-skip-pending-rebuild", L"--test-mutate-state-after-prepare"},
                                              SetupPendingApplied),
                    "pending_final_check_failure scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"prepare_failure",
                                              {L"--test-fail-prepare"}, nullptr),
                    "prepare_failure scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"ipc_channel_failure",
                                              {L"--test-fail-ipc-channel"}, nullptr),
                    "ipc_channel_failure scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"stop_event_failure",
                                              {L"--test-fail-stop-event"}, nullptr),
                    "stop_event_failure scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"ready_event_failure",
                                              {L"--test-fail-ready-event"}, nullptr),
                    "ready_event_failure scenario completed");
    requireScenario(RunExpectedStartupFailure(serviceExe, fixtureDir, workRoot, L"run_wait_failure",
                                              {L"--test-invalidate-stop-before-run"}, nullptr),
                    "run_wait_failure scenario completed");
    requireScenario(RunLegacyOnlyScenario(serviceExe, fixtureDir, workRoot),
                    "legacy_only scenario completed");

    if (g_failures != 0) {
        std::fprintf(stderr, "%d service lifecycle test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All service lifecycle tests passed\n");
    return 0;
}
