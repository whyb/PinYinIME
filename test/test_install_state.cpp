#include "../shared/install_state.h"
#include "../shared/file_operations.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "../shared/runtime_paths.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

bool WriteText(const std::wstring& path, const char* text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const DWORD size = static_cast<DWORD>(std::strlen(text));
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text, size, &written, nullptr);
    CloseHandle(file);
    return ok && written == size;
}

std::wstring Join(const std::wstring& left, const wchar_t* right) {
    return pinyin_paths::JoinPath(left, right);
}

}  // namespace

int wmain() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t name[160] = {};
    swprintf_s(name, L"PinyinIME_InstallStateTest_%lu_%llu",
               static_cast<unsigned long>(GetCurrentProcessId()),
               static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring root = std::wstring(temp) + name;
    const std::wstring installRoot = Join(root, L"InstallRoot");
    const std::wstring versionId = L"0.1.7-20261231-test";
    const std::wstring versionDir = Join(Join(installRoot, L"versions"), versionId.c_str());
    const std::wstring dataDir = Join(root, L"ProgramData\\PinyinIME\\dict");
    const std::wstring dictDir = Join(dataDir, versionId.c_str());
    pinyin_paths::EnsureDirectoryW(versionDir);
    pinyin_paths::EnsureDirectoryW(dictDir);

    const std::wstring statePath = install_state::StatePathForRoot(installRoot);
    Check(statePath == Join(installRoot, L"maintenance\\install-state"),
          "state path is under InstallRoot maintenance");
    Check(install_state::DefaultPath().find(L"\\maintenance\\install-state") !=
              std::wstring::npos,
          "default state path uses protected maintenance directory");
    Check(install_state::LegacyProgramDataPath().find(
              L"PinyinIME\\install-state.ini") != std::wstring::npos,
          "legacy ProgramData path is identified separately");

    const std::wstring expectedFile = Join(versionDir, L"PinyinIME.exe");
    Check(WriteText(expectedFile, "binary"), "write expected file");
    install_state::FileFingerprint expected;
    std::wstring error;
    Check(install_state::ComputeFileFingerprint(expectedFile, &expected, &error),
          "compute expected fingerprint");
    expected.path = pinyin_paths::Utf8FromWide(expectedFile);

    const std::wstring stagedIme = Join(root, L"PinyinIMEIMMx86.ime.new-test");
    const std::wstring targetIme = Join(root, L"System32\\PinyinIMEIMMx86.ime");
    pinyin_paths::EnsureDirectoryW(Join(root, L"System32"));
    Check(WriteText(targetIme, "new-ime"), "write pending rename target");
    Check(WriteText(stagedIme, "staged"), "write staged rename source");
    install_state::FileFingerprint imeFingerprint;
    Check(install_state::ComputeFileFingerprint(targetIme, &imeFingerprint, &error),
          "compute pending rename target fingerprint");

    install_state::Record record;
    record.state = install_state::State::BackedUp;
    record.operation = install_state::Operation::Upgrade;
    record.operation_id = "op-20261231-1";
    record.version = "0.1.7";
    record.version_id = pinyin_paths::Utf8FromWide(versionId);
    record.install_root = pinyin_paths::Utf8FromWide(installRoot);
    record.install_dir = pinyin_paths::Utf8FromWide(versionDir);
    record.dict_dir = pinyin_paths::Utf8FromWide(dictDir);
    record.user_sid = "S-1-5-21-1000";
    record.detail = "transaction test";
    record.previous_version = "0.1.6";
    record.previous_install_root = record.install_root;
    record.previous_version_dir = pinyin_paths::Utf8FromWide(Join(installRoot, L"versions\\0.1.6-old"));
    record.previous_dict_dir = pinyin_paths::Utf8FromWide(Join(dataDir, L"0.1.6-old"));
    record.previous_flat_layout = false;
    record.settings_backup_path = pinyin_paths::Utf8FromWide(Join(root, L"backup-settings.json"));
    record.user_dict_backup_path = pinyin_paths::Utf8FromWide(Join(root, L"backup-user.dict"));
    record.expected_files.push_back(expected);
    record.replacements.push_back({
        pinyin_paths::Utf8FromWide(targetIme),
        pinyin_paths::Utf8FromWide(targetIme + L".old-test"),
    });
    record.pending_renames.push_back({
        pinyin_paths::Utf8FromWide(stagedIme),
        pinyin_paths::Utf8FromWide(targetIme),
        imeFingerprint.size,
        imeFingerprint.hash,
    });

    Check(install_state::Save(record, statePath, &error), "save v2 record");
    install_state::Record loaded;
    Check(install_state::Load(&loaded, statePath, &error), "load v2 record");
    Check(loaded.state == install_state::State::BackedUp &&
              loaded.operation == install_state::Operation::Upgrade &&
              loaded.operation_id == record.operation_id &&
              loaded.version_id == record.version_id &&
              loaded.install_root == record.install_root &&
              loaded.install_dir == record.install_dir &&
              loaded.dict_dir == record.dict_dir &&
              loaded.preserve_user_data == record.preserve_user_data,
          "round trip scalar fields");
    Check(loaded.expected_files.size() == 1 &&
              loaded.expected_files[0].path == expected.path &&
              loaded.expected_files[0].size == expected.size &&
              loaded.expected_files[0].hash == expected.hash,
          "round trip expected file list");
    Check(loaded.replacements.size() == 1 &&
              loaded.replacements[0].backup_path == record.replacements[0].backup_path,
          "round trip replacement list");
    Check(loaded.pending_renames.size() == 1 &&
              loaded.pending_renames[0].target_hash == imeFingerprint.hash &&
              loaded.pending_renames[0].target_size == imeFingerprint.size,
          "round trip pending rename list");

    Check(install_state::VerifyFiles(loaded, &error), "verify expected file succeeds");
    Check(WriteText(expectedFile, "corrupt"), "corrupt expected file");
    Check(!install_state::VerifyFiles(loaded, &error), "verify expected file detects corruption");
    Check(WriteText(expectedFile, "binary"), "restore expected file");

    bool pendingApplied = false;
    Check(install_state::VerifyPendingRenamesApplied(loaded, &pendingApplied, &error) &&
              !pendingApplied,
          "pending rename is not applied before reboot");
    DeleteFileW(stagedIme.c_str());
    Check(install_state::VerifyPendingRenamesApplied(loaded, &pendingApplied, &error) &&
              pendingApplied,
          "pending rename is applied after staged source disappears");
    Check(WriteText(targetIme, "wrong"), "corrupt post-reboot target");
    Check(!install_state::VerifyPendingRenamesApplied(loaded, &pendingApplied, &error),
          "post-reboot target fingerprint mismatch is detected");
    Check(WriteText(targetIme, "new-ime"), "restore post-reboot target");

    install_state::Record invalid = record;
    invalid.install_root = "C:\\";
    Check(!install_state::Save(invalid, statePath, &error), "drive root install root rejected");
    invalid = record;
    invalid.install_root = "\\\\server\\share\\PinyinIME";
    Check(!install_state::Save(invalid, statePath, &error), "UNC install root rejected");
    invalid = record;
    invalid.install_dir = pinyin_paths::Utf8FromWide(Join(root, L"outside"));
    Check(!install_state::Save(invalid, statePath, &error),
          "version directory outside install root rejected");
    invalid = record;
    invalid.install_dir = pinyin_paths::Utf8FromWide(Join(installRoot, L"versions\\..\\outside"));
    Check(!install_state::Save(invalid, statePath, &error),
          "parent traversal in state path rejected");

    // Legacy ProgramData format 1 files are recognized as untrusted old state
    // and are never interpreted as executable transaction instructions.
    const std::wstring legacyPath = Join(root, L"legacy-install-state.ini");
    Check(WriteText(legacyPath,
                    "[install]\nsignature=PinyinIME-install-state\nformat=1\n"),
          "write legacy format file");
    install_state::Record legacy;
    Check(!install_state::Load(&legacy, legacyPath, &error) &&
              error.find(L"格式") != std::wstring::npos,
          "legacy format 1 state is rejected as unsupported");

    Check(install_state::Save(record, statePath, &error), "overwrite state atomically");
    Check(install_state::Remove(statePath, &error), "remove state");
    Check(!install_state::Load(&loaded, statePath, &error), "removed state is absent");

    size_t ignored = 0;
    pinyin_file_ops::DeleteTreeImmediate(root, &ignored);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d install state test(s) failed.\n", g_failures);
        return 1;
    }
    std::puts("PASS: install state");
    return 0;
}
