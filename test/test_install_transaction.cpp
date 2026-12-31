#include "../installer/install_transaction.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../shared/file_operations.h"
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

std::string ReadText(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    char buffer[256] = {};
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    return ok ? std::string(buffer, read) : std::string();
}

std::wstring Join(const std::wstring& a, const wchar_t* b) {
    return pinyin_paths::JoinPath(a, b);
}

struct Fixture {
    std::wstring root;
    std::wstring oldVersionDir;
    std::wstring newVersionDir;
    std::wstring oldDictDir;
    std::wstring newDictDir;
    std::wstring fakeSystemDir;
    std::wstring imeTarget;
    std::wstring statePath;
    std::wstring newUninstaller;
    std::wstring oldUninstaller;
    std::wstring newIme;
    std::wstring newExe;
};

bool PrepareDirectories(const Fixture& fx) {
    pinyin_paths::EnsureDirectoryW(fx.root);
    pinyin_paths::EnsureDirectoryW(Join(fx.root, L"versions"));
    pinyin_paths::EnsureDirectoryW(fx.oldVersionDir);
    pinyin_paths::EnsureDirectoryW(fx.newVersionDir);
    pinyin_paths::EnsureDirectoryW(fx.oldDictDir);
    pinyin_paths::EnsureDirectoryW(fx.newDictDir);
    pinyin_paths::EnsureDirectoryW(fx.fakeSystemDir);
    return true;
}

install_state::Record BuildRecord(const Fixture& fx) {
    install_state::Record record;
    record.state = install_state::State::BackedUp;
    record.operation = install_state::Operation::Upgrade;
    record.operation_id = "tx-test-op";
    record.version = "0.1.7";
    record.version_id = "0.1.7-test";
    record.install_root = pinyin_paths::Utf8FromWide(fx.root);
    record.install_dir = pinyin_paths::Utf8FromWide(fx.newVersionDir);
    record.dict_dir = pinyin_paths::Utf8FromWide(fx.newDictDir);
    record.user_sid = "S-1-5-21-test";
    record.previous_version = "0.1.6";
    record.previous_install_root = record.install_root;
    record.previous_version_dir = pinyin_paths::Utf8FromWide(fx.oldVersionDir);
    record.previous_dict_dir = pinyin_paths::Utf8FromWide(fx.oldDictDir);
    record.previous_flat_layout = false;
    record.expected_files.push_back({
        pinyin_paths::Utf8FromWide(fx.newExe), 0, std::string()});
    return record;
}

bool ResetFilesAndRecord(const Fixture& fx, install_state::Record* record) {
    if (record == nullptr) return false;
    PrepareDirectories(fx);
    WriteText(fx.imeTarget, "old-ime");
    WriteText(fx.oldUninstaller, "old-uninstaller");
    WriteText(fx.newUninstaller, "new-uninstaller");
    WriteText(fx.newIme, "new-ime");
    WriteText(fx.newExe, "new-exe");
    WriteText(Join(fx.oldVersionDir, L"PinyinIME.exe"), "old-exe");
    *record = BuildRecord(fx);
    install_state::FileFingerprint fingerprint;
    std::wstring error;
    if (!install_state::ComputeFileFingerprint(fx.newExe, &fingerprint, &error)) {
        return false;
    }
    fingerprint.path = pinyin_paths::Utf8FromWide(fx.newExe);
    record->expected_files.clear();
    record->expected_files.push_back(fingerprint);
    return installer_tx::SaveState(*record, fx.statePath, &error);
}

installer_tx::TransactionTestHooks MakeHooks(const Fixture& fx,
                                             std::string* failStage) {
    installer_tx::TransactionTestHooks hooks;
    hooks.legacy_ime_target = [&fx]() { return fx.imeTarget; };
    hooks.before_stage = [failStage](const char* stage) {
        return failStage == nullptr || failStage->empty() ||
               *failStage != stage;
    };
    hooks.maintenance = [](const std::wstring&, const std::wstring&,
                           const std::wstring&) { return true; };
    hooks.stop_service = [](const std::wstring&) { return true; };
    hooks.start_service = [](const std::wstring&) { return true; };
    hooks.verify_runtime = [](const std::wstring&, std::wstring*) { return true; };
    hooks.write_uninstall = [](const std::wstring&, const std::wstring&) {
        return true;
    };
    hooks.common_shortcuts = [](const std::wstring&, const std::wstring&,
                                bool, bool) { return true; };
    hooks.user_context = [](const std::wstring&, const std::wstring&,
                            bool, bool, bool, bool) { return true; };
    hooks.cleanup = [](const install_state::Record&) {};
    return hooks;
}

bool IsDir(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void CleanupTree(const std::wstring& root) {
    size_t failures = 0;
    pinyin_file_ops::DeleteTreeImmediate(root, &failures);
}

}  // namespace

int wmain() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t name[160] = {};
    swprintf_s(name, L"PinyinIME_TxTest_%lu_%llu",
               static_cast<unsigned long>(GetCurrentProcessId()),
               static_cast<unsigned long long>(GetTickCount64()));
    Fixture fx;
    fx.root = std::wstring(temp) + name;
    fx.oldVersionDir = Join(Join(fx.root, L"versions"), L"0.1.6-old");
    fx.newVersionDir = Join(Join(fx.root, L"versions"), L"0.1.7-test");
    fx.oldDictDir = Join(Join(fx.root, L"old-dict"), L"0.1.6-old");
    fx.newDictDir = Join(Join(fx.root, L"new-dict"), L"0.1.7-test");
    fx.fakeSystemDir = Join(fx.root, L"fake-system");
    fx.imeTarget = Join(fx.fakeSystemDir, L"PinyinIMEIMMx86.ime");
    fx.statePath = Join(Join(fx.root, L"maintenance"), L"install-state");
    fx.newUninstaller = Join(fx.newVersionDir, L"uninstaller.exe");
    fx.oldUninstaller = Join(fx.root, L"uninstaller.exe");
    fx.newIme = Join(fx.newVersionDir, L"PinyinIMEIMMx86.ime");
    fx.newExe = Join(fx.newVersionDir, L"PinyinIME.exe");

    // Successful commit with test adapters: new files become active and the
    // transaction state reaches Normal.
    {
        install_state::Record record;
        Check(ResetFilesAndRecord(fx, &record), "prepare success fixture");
        std::string failStage;
        installer_tx::TransactionTestHooks hooks = MakeHooks(fx, &failStage);
        installer_tx::g_transaction_test_hooks = &hooks;
        std::wstring warning, error;
        const installer_tx::InstallSwitchResult result =
            installer_tx::ExecutePreparedInstall(&record, fx.statePath,
                                                 &warning, &error);
        installer_tx::g_transaction_test_hooks = nullptr;
        Check(result == installer_tx::InstallSwitchResult::Committed,
              "transaction commits with test adapters");
        Check(ReadText(fx.imeTarget) == "new-ime",
              "committed transaction installs new IME image");
        Check(ReadText(fx.oldUninstaller) == "new-uninstaller",
              "committed transaction replaces fixed uninstaller");
        Check(IsDir(fx.newVersionDir), "committed version directory remains");
        install_state::Record loaded;
        std::wstring loadError;
        Check(install_state::Load(&loaded, fx.statePath, &loadError) &&
                  loaded.state == install_state::State::Normal,
              "committed transaction writes Normal state");
    }

    // Each injected failure in steps 5-7 must restore the old files and remove
    // the newly deployed directory.
    const char* failStages[] = {
        "before_ime_replace",
        "after_ime_replace",
        "before_service_task",
        "before_service_start",
        "after_verify",
        "before_uninstaller_replace",
        "before_shortcuts",
        "before_uninstall_registry",
    };
    for (const char* stage : failStages) {
        CleanupTree(fx.root);
        install_state::Record record;
        Check(ResetFilesAndRecord(fx, &record), "prepare rollback fixture");
        std::string failStage(stage);
        installer_tx::TransactionTestHooks hooks = MakeHooks(fx, &failStage);
        installer_tx::g_transaction_test_hooks = &hooks;
        std::wstring warning, error;
        const installer_tx::InstallSwitchResult result =
            installer_tx::ExecutePreparedInstall(&record, fx.statePath,
                                                 &warning, &error);
        installer_tx::g_transaction_test_hooks = nullptr;
        Check(result == installer_tx::InstallSwitchResult::Failed,
              stage);
        Check(ReadText(fx.imeTarget) == "old-ime",
              "rollback restores old IME image");
        Check(ReadText(fx.oldUninstaller) == "old-uninstaller",
              "rollback restores old uninstaller");
        Check(IsDir(fx.oldVersionDir), "rollback keeps old version directory");
        Check(!IsDir(fx.newVersionDir), "rollback removes new version directory");
    }

    // Rollback must keep the first root-cause error instead of overwriting it
    // with a later registration/service failure.
    CleanupTree(fx.root);
    {
        install_state::Record record;
        Check(ResetFilesAndRecord(fx, &record), "prepare rollback error fixture");
        std::string failStage;
        installer_tx::TransactionTestHooks hooks = MakeHooks(fx, &failStage);
        hooks.stop_service = [](const std::wstring&) { return false; };
        hooks.maintenance = [](const std::wstring&, const std::wstring&,
                               const std::wstring& command) {
            return command != L"--maintenance-update-registration-paths";
        };
        installer_tx::g_transaction_test_hooks = &hooks;
        std::wstring rollbackError;
        const bool rolledBack =
            installer_tx::RevertActiveSwitch(&record, true, &rollbackError);
        installer_tx::g_transaction_test_hooks = nullptr;
        Check(!rolledBack, "rollback reports failure");
        Check(rollbackError.find(L"无法停止新版本词库服务") != std::wstring::npos &&
                  rollbackError.find(L"恢复旧版本注册路径失败") != std::wstring::npos,
              "rollback preserves all root-cause errors");
    }

    // Recovery of a Prepared/BackedUp record (crash before switch) removes the
    // unpublished target directories and the state file.
    CleanupTree(fx.root);
    {
        install_state::Record record;
        Check(ResetFilesAndRecord(fx, &record), "prepare recovery fixture");
        std::wstring detail;
        const installer_tx::RecoveryResult recovered =
            installer_tx::RecoverInstallTransaction(fx.root, &detail);
        Check(recovered == installer_tx::RecoveryResult::Recovered,
              "prepared transaction recovery succeeds");
        Check(!IsDir(fx.newVersionDir) && !IsDir(fx.newDictDir),
              "prepared recovery removes unpublished directories");
        Check(GetFileAttributesW(fx.statePath.c_str()) == INVALID_FILE_ATTRIBUTES,
              "prepared recovery removes transaction state");
    }

    CleanupTree(fx.root);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d install transaction test(s) failed.\n", g_failures);
        return 1;
    }
    std::puts("PASS: install transaction");
    return 0;
}
