#include "../installer/uninstall_flow.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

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

bool IsDir(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

}  // namespace

int wmain() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t name[160] = {};
    swprintf_s(name, L"PinyinIME_UninstallTest_%lu_%llu",
               static_cast<unsigned long>(GetCurrentProcessId()),
               static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring root = std::wstring(temp) + name;
    const std::wstring versionDir =
        pinyin_paths::JoinPath(pinyin_paths::JoinPath(root, L"versions"), L"0.1.7-test");
    const std::wstring dictDir = pinyin_paths::JoinPath(root, L"dict\\0.1.7-test");
    pinyin_paths::EnsureDirectoryW(versionDir);
    pinyin_paths::EnsureDirectoryW(dictDir);
    WriteText(pinyin_paths::JoinPath(versionDir, L"PinyinIME.exe"), "exe");
    WriteText(pinyin_paths::JoinPath(dictDir, L"dict.bin"), "dict");

    Check(installer::ResolveUninstallRoot(versionDir) == root,
          "uninstall root is derived from installed version directory");

    install_state::Record record;
    record.state = install_state::State::Uninstalling;
    record.operation = install_state::Operation::Uninstall;
    record.operation_id = "uninstall-test";
    record.version = "0.1.7";
    record.version_id = "0.1.7-test";
    record.install_root = pinyin_paths::Utf8FromWide(root);
    record.install_dir = pinyin_paths::Utf8FromWide(versionDir);
    record.dict_dir = pinyin_paths::Utf8FromWide(dictDir);
    record.preserve_user_data = false;
    const std::wstring statePath = installer_tx::StatePathFor(root);
    Check(installer_tx::SaveState(record, statePath, nullptr),
          "save interrupted uninstall state");
    bool preserve = true;
    bool found = false;
    Check(installer::ReadPendingUninstallPreserveChoice(root, &preserve, &found) &&
              found && !preserve,
          "interrupted uninstall restores saved preserve choice");

    const std::wstring flatExe = pinyin_paths::JoinPath(root, L"PinyinIME.exe");
    const std::wstring flatIme =
        pinyin_paths::JoinPath(root, L"PinyinIMEIMMx86.ime");
    WriteText(flatExe, "old");
    WriteText(flatIme, "old");
    size_t deferred = 0;
    installer::CleanupFlatProductEntries(root, &deferred);
    Check(!installer_tx::FileExists(flatExe) && !installer_tx::FileExists(flatIme),
          "old flat product files are removed");
    Check(deferred == 0, "unlocked flat files are deleted immediately");

    const std::wstring tree = pinyin_paths::JoinPath(root, L"tree");
    pinyin_paths::EnsureDirectoryW(pinyin_paths::JoinPath(tree, L"nested"));
    WriteText(pinyin_paths::JoinPath(pinyin_paths::JoinPath(tree, L"nested"),
                                     L"file.bin"), "x");
    Check(installer::SafeRemoveTree(tree, &deferred) && !IsDir(tree),
          "unlocked tree is removed");

    size_t failures = 0;
    pinyin_file_ops::DeleteTreeImmediate(root, &failures);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d uninstall flow test(s) failed.\n", g_failures);
        return 1;
    }
    std::puts("PASS: uninstall flow");
    return 0;
}
