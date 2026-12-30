// Persistence, corruption handling, and FNV-1a verification tests.
#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../shared/install_state.h"
#include "../shared/runtime_paths.h"
#include "../service/service_startup.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (condition) {
        std::printf("PASS: %s\n", message);
    } else {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
    return result;
}

bool WriteBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    size_t total = 0;
    bool ok = true;
    while (total < bytes.size()) {
        const DWORD request = static_cast<DWORD>(
            std::min<size_t>(bytes.size() - total, 64u * 1024u));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + total, request, &written, nullptr) ||
            written == 0) {
            ok = false;
            break;
        }
        total += written;
    }
    CloseHandle(file);
    return ok;
}

bool ReadBytes(const std::wstring& path, std::string* bytes) {
    if (!bytes) return false;
    bytes->clear();
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    bytes->resize(static_cast<size_t>(size.QuadPart));
    size_t total = 0;
    bool ok = true;
    while (total < bytes->size()) {
        const DWORD request = static_cast<DWORD>(
            std::min<size_t>(bytes->size() - total, 64u * 1024u));
        DWORD read = 0;
        if (!ReadFile(file, bytes->data() + total, request, &read, nullptr) ||
            read == 0) {
            ok = false;
            break;
        }
        total += read;
    }
    CloseHandle(file);
    return ok;
}

void RemoveTree(const std::wstring& path) {
    const std::wstring pattern = path + L"\\*";
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = path + L"\\" + data.cFileName;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveTree(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(path.c_str());
}

bool HasTempStateFile(const std::wstring& statePath) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW((statePath + L".tmp-*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    FindClose(find);
    return true;
}

bool SameRecord(const install_state::Record& left,
                const install_state::Record& right) {
    if (left.state != right.state || left.version != right.version ||
        left.install_dir != right.install_dir ||
        left.pending_root != right.pending_root ||
        left.rename_registered != right.rename_registered ||
        left.detail != right.detail ||
        left.pending_files.size() != right.pending_files.size()) {
        return false;
    }
    for (size_t i = 0; i < left.pending_files.size(); ++i) {
        if (left.pending_files[i].relative_path != right.pending_files[i].relative_path ||
            left.pending_files[i].size != right.pending_files[i].size ||
            left.pending_files[i].hash != right.pending_files[i].hash) {
            return false;
        }
    }
    return true;
}

int RunTests() {
    wchar_t tempBuffer[MAX_PATH] = {};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempBuffer);
    if (tempLength == 0 || tempLength >= MAX_PATH) {
        std::fprintf(stderr, "FAIL: GetTempPathW\n");
        return 1;
    }

    const std::wstring root = std::wstring(tempBuffer) +
        L"pinyinime_install_state_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(root.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        std::fprintf(stderr, "FAIL: create temp root\n");
        return 1;
    }

    const std::wstring appDir = root + L"\\app";
    const std::wstring payloadPath = appDir + L"\\PinyinIMETSFx64.dll";
    const std::wstring stateDir = root + L"\\PinyinIME";
    const std::wstring statePath = stateDir + L"\\install-state.ini";

    if (!CreateDirectoryW(appDir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        std::fprintf(stderr, "FAIL: create app dir\n");
        RemoveTree(root);
        return 1;
    }
    if (!WriteBytes(payloadPath, "hello")) {
        std::fprintf(stderr, "FAIL: write payload\n");
        RemoveTree(root);
        return 1;
    }

    SetEnvironmentVariableW(L"ProgramData", root.c_str());
    Check(install_state::DefaultPath() == statePath,
          "default path uses ProgramData and install-state.ini");

    install_state::Record absent;
    std::wstring error;
    Check(!install_state::Load(&absent, statePath, &error),
          "missing state file does not load");
    Check(install_state::Remove(statePath, &error),
          "removing a missing state file succeeds");
    {
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition == pinyin_service::InstallStateDisposition::Normal &&
                  pinyin_service::ShouldStartService(decision),
              "missing install state resolves to normal startup");
    }

    install_state::PendingFile fingerprint;
    Check(install_state::ComputeFileFingerprint(payloadPath, &fingerprint, &error),
          "file fingerprint computation succeeds");
    Check(fingerprint.size == 5 && fingerprint.hash == "a430d84680aabd0b",
          "FNV-1a 64 fingerprint matches known hello vector");
    Check(install_state::Fnv1a64("hello", 5) == 0xa430d84680aabd0bULL,
          "in-memory FNV-1a 64 matches file fingerprint");

    install_state::Record record;
    record.state = install_state::State::PendingReboot;
    record.version = "1.2.3-test";
    record.install_dir = WideToUtf8(appDir);
    record.pending_root = ".pending\\1.2.3-test";
    record.rename_registered = true;
    record.detail = "等待重启后替换正在使用的组件";
    fingerprint.relative_path = "PinyinIMETSFx64.dll";
    record.pending_files.push_back(fingerprint);

    Check(install_state::Save(record, statePath, &error),
          "pending state save succeeds");
    Check(!HasTempStateFile(statePath),
          "atomic save leaves no temporary state file");

    std::string stateBytes;
    Check(ReadBytes(statePath, &stateBytes), "state file can be read");
    Check(stateBytes.find(record.detail) != std::string::npos,
          "state file stores detail as UTF-8");
    {
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition ==
                  pinyin_service::InstallStateDisposition::PendingRebootApplied &&
                  pinyin_service::ShouldStartService(decision) &&
                  pinyin_service::ShouldFinalizePendingReboot(decision),
              "PendingReboot with verified files permits startup and finalization");
    }

    install_state::Record loaded;
    Check(install_state::Load(&loaded, statePath, &error),
          "pending state load succeeds");
    Check(SameRecord(record, loaded), "state round-trip preserves all fields");
    std::string legacyBytes = stateBytes;
    const size_t rootLine = legacyBytes.find("pending_root=");
    if (rootLine != std::string::npos) {
        const size_t rootEnd = legacyBytes.find('\n', rootLine);
        legacyBytes.erase(rootLine, rootEnd == std::string::npos
            ? std::string::npos : rootEnd - rootLine + 1);
    }
    Check(WriteBytes(statePath, legacyBytes), "legacy state without pending_root written");
    install_state::Record legacyLoaded;
    Check(install_state::Load(&legacyLoaded, statePath, &error) &&
          legacyLoaded.pending_root.empty() &&
          legacyLoaded.pending_files.size() == record.pending_files.size(),
          "state without pending_root remains backward compatible");
    Check(WriteBytes(statePath, stateBytes), "modern state restored");
    Check(install_state::VerifyFiles(loaded, &error),
          "verified pending file size and hash match");

    Check(WriteBytes(payloadPath, "HELLO"), "tampered file rewritten with same size");
    Check(!install_state::VerifyFiles(loaded, &error),
          "same-size tampering is detected by hash");
    {
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition ==
                  pinyin_service::InstallStateDisposition::PendingRebootNotApplied &&
                  !pinyin_service::ShouldStartService(decision),
              "PendingReboot with unapplied files blocks startup");
    }
    Check(WriteBytes(payloadPath, "hello"), "original pending file restored");
    Check(install_state::VerifyFiles(loaded, &error),
          "restored pending file verifies again");
    {
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition ==
                  pinyin_service::InstallStateDisposition::PendingRebootApplied,
              "restored PendingReboot file set becomes startable again");
    }

    Check(DeleteFileW(payloadPath.c_str()) != FALSE, "pending file removed");
    Check(!install_state::VerifyFiles(loaded, &error),
          "missing pending file fails verification");

    {
        install_state::Record repair = record;
        repair.state = install_state::State::RepairRequired;
        repair.detail = "interrupted core replacement";
        Check(install_state::Save(repair, statePath, &error),
              "RepairRequired state saved");
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.state == install_state::State::RepairRequired &&
                  decision.disposition ==
                      pinyin_service::InstallStateDisposition::RepairRequired &&
                  !pinyin_service::ShouldStartService(decision) &&
                  !pinyin_service::ShouldFinalizePendingReboot(decision),
              "RepairRequired is distinct from PendingReboot and blocks startup");
    }
    {
        install_state::Record normal = record;
        normal.state = install_state::State::Normal;
        Check(install_state::Save(normal, statePath, &error),
              "Normal state saved");
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition ==
                  pinyin_service::InstallStateDisposition::Normal &&
                  pinyin_service::ShouldStartService(decision),
              "Normal state allows startup");
    }
    Check(WriteBytes(statePath,
                     "[install]\n"
                     "signature=PinyinIME-install-state\n"
                     "format=1\n"
                     "state=PendingReboot\n"),
          "corrupt state file written");
    install_state::Record corrupt;
    Check(!install_state::Load(&corrupt, statePath, &error),
          "truncated state file is rejected");
    {
        const auto decision = pinyin_service::EvaluateInstallState(statePath);
        Check(decision.disposition ==
                  pinyin_service::InstallStateDisposition::Invalid &&
                  !pinyin_service::ShouldStartService(decision),
              "corrupt install state blocks startup");
    }

    Check(WriteBytes(statePath,
                     "[install]\n"
                     "signature=PinyinIME-install-state\n"
                     "format=1\n"
                     "state=InvalidState\n"
                     "version=1\n"
                     "install_dir=C%3A%5Ctemp%5Capp\n"
                     "rename_registered=0\n"
                     "detail=bad\n"
                     "pending_count=0\n"),
          "invalid-state file written");
    Check(!install_state::Load(&corrupt, statePath, &error),
          "invalid state enum is rejected");

    Check(install_state::Remove(statePath, &error),
          "existing state file removal succeeds");
    Check(!install_state::Load(&corrupt, statePath, &error),
          "removed state file no longer loads");
    Check(install_state::Remove(statePath, &error),
          "second removal remains idempotent");

    {
        const std::wstring rawDir = L"C:\\Program Files\\PinyinIME\\";
        const std::wstring trimmed =
            pinyin_paths::TrimTrailingDirectorySeparators(rawDir);
        Check(trimmed == L"C:\\Program Files\\PinyinIME",
              "directory trimming removes the trailing separator");
        Check(pinyin_paths::TrimTrailingDirectorySeparators(L"C:\\") == L"C:\\",
              "directory trimming preserves a drive root");

        const std::wstring quotedRaw =
            pinyin_paths::QuoteCommandLineArgument(rawDir);
        Check(quotedRaw == L"\"C:\\Program Files\\PinyinIME\\\\\"",
              "argument quoting doubles a trailing separator before the quote");

        const std::wstring command =
            L"PinyinIME.exe --maintenance-register-files --install-dir " +
            quotedRaw;
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(command.c_str(), &argc);
        Check(argv != nullptr && argc == 4 &&
                  std::wstring(argv[3]) == rawDir,
              "quoted trailing-slash directory round-trips through CommandLineToArgvW");
        if (argv) LocalFree(argv);

        const std::wstring normalizedCommand =
            L"PinyinIME.exe --maintenance-register-files --install-dir " +
            pinyin_paths::QuoteCommandLineArgument(trimmed);
        argc = 0;
        argv = CommandLineToArgvW(normalizedCommand.c_str(), &argc);
        Check(argv != nullptr && argc == 4 &&
                  std::wstring(argv[3]) == trimmed,
              "normalized maintenance directory reaches the child unchanged");
        if (argv) LocalFree(argv);
    }

    RemoveTree(root);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d install state test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All install state tests passed\n");
    return 0;
}

} // namespace

int main() {
    try {
        return RunTests();
    } catch (...) {
        std::fprintf(stderr, "FAIL: unhandled test exception\n");
        return 1;
    }
}
