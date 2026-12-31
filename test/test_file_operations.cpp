#include "../shared/file_operations.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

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
    if (!ok) return {};
    return std::string(buffer, read);
}

std::wstring Join(const std::wstring& a, const wchar_t* b) {
    return a + L"\\" + b;
}

}  // namespace

int wmain() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    wchar_t rootName[128] = {};
    swprintf_s(rootName, L"PinyinIME_FileOpsTest_%lu_%llu",
               static_cast<unsigned long>(GetCurrentProcessId()),
               static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring root = std::wstring(temp) + rootName;
    CreateDirectoryW(root.c_str(), nullptr);

    const std::wstring source = Join(root, L"source.bin");
    const std::wstring target = Join(root, L"target.bin");
    Check(WriteText(source, "new"), "write source");
    Check(WriteText(target, "old"), "write old target");

    const pinyin_file_ops::ReplaceResult replaced =
        pinyin_file_ops::ReplaceFileInUse(source, target);
    Check(replaced.outcome == pinyin_file_ops::ReplaceOutcome::Replaced,
          "replace existing succeeds");
    Check(ReadText(target) == "new", "destination contains new bytes");
    Check(!replaced.backup_path.empty() && ReadText(replaced.backup_path) == "old",
          "old destination renamed to unique backup");
    if (!replaced.backup_path.empty()) DeleteFileW(replaced.backup_path.c_str());

    const std::wstring missing = Join(root, L"missing.bin");
    const pinyin_file_ops::ReplaceResult missingResult =
        pinyin_file_ops::ReplaceFileInUse(missing, target);
    Check(missingResult.outcome == pinyin_file_ops::ReplaceOutcome::Failed,
          "missing source fails");
    Check(ReadText(target) == "new", "failed replacement leaves destination");

    // Lock the source so CopyFile fails after the destination has been renamed;
    // ReplaceFileInUse must restore the old destination immediately.
    Check(WriteText(source, "replacement"), "rewrite source");
    HANDLE sourceLock = CreateFileW(source.c_str(), GENERIC_READ | GENERIC_WRITE,
                                    0, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(sourceLock != INVALID_HANDLE_VALUE, "open source without sharing");
    const pinyin_file_ops::ReplaceResult restoreResult =
        pinyin_file_ops::ReplaceFileInUse(source, target);
    if (sourceLock != INVALID_HANDLE_VALUE) CloseHandle(sourceLock);
    Check(restoreResult.outcome == pinyin_file_ops::ReplaceOutcome::Failed,
          "locked source fails replacement");
    Check(ReadText(target) == "new", "destination restored after copy failure");
    Check(!pinyin_file_ops::IsExistingFile(restoreResult.backup_path),
          "restored backup path no longer exists");

    // RemoveOrDefer renames then defers deletion when the path is locked. This
    // test only exercises the no-defer path; reboot scheduling itself requires
    // an elevated VM test.
    const std::wstring removable = Join(root, L"remove.bin");
    Check(WriteText(removable, "x"), "write removable");
    HANDLE denyDelete = CreateFileW(removable.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    const pinyin_file_ops::RemoveResult lockedRemove =
        pinyin_file_ops::RemoveOrDefer(removable, false);
    if (denyDelete != INVALID_HANDLE_VALUE) CloseHandle(denyDelete);
    Check(lockedRemove.outcome == pinyin_file_ops::RemoveOutcome::Failed,
          "locked file is not deleted when defer is disabled");
    Check(WriteText(removable, "x"), "write removable again");
    const pinyin_file_ops::RemoveResult immediateRemove =
        pinyin_file_ops::RemoveOrDefer(removable, false);
    Check(immediateRemove.outcome == pinyin_file_ops::RemoveOutcome::Removed,
          "unlocked file deletes immediately");
    Check(!pinyin_file_ops::IsExistingFile(removable), "removed file is gone");

    const std::wstring tree = Join(root, L"tree");
    const std::wstring child = Join(tree, L"child");
    CreateDirectoryW(tree.c_str(), nullptr);
    CreateDirectoryW(child.c_str(), nullptr);
    const std::wstring childFile = Join(child, L"file.bin");
    Check(WriteText(childFile, "child"), "write nested file");
    std::vector<std::wstring> files;
    std::vector<std::wstring> dirs;
    pinyin_file_ops::CollectDirectoryFilesAndDirsPostOrder(tree, &files, &dirs);
    Check(files.size() == 1 && files[0] == childFile, "nested file collected");
    Check(dirs.size() == 2 && _wcsicmp(dirs[0].c_str(), child.c_str()) == 0 &&
              _wcsicmp(dirs[1].c_str(), tree.c_str()) == 0,
          "directories are post-order from child to root");

    size_t failures = 0;
    Check(pinyin_file_ops::DeleteTreeImmediate(tree, &failures) && failures == 0,
          "delete tree immediately");
    Check(!pinyin_file_ops::IsExistingDirectory(tree), "tree removed");

    const std::wstring targetForStage = Join(root, L"stable.ime");
    Check(WriteText(targetForStage, "old"), "write stable target");
    std::wstring staged;
    std::wstring stageError;
    Check(pinyin_file_ops::StageFileForRebootReplace(
              source, targetForStage, &staged, &stageError),
          "stage same-volume replacement copy");
    Check(!staged.empty() && pinyin_file_ops::IsExistingFile(staged),
          "staged file exists");
    Check(ReadText(staged) == "replacement", "staged file contains source bytes");
    if (!staged.empty()) DeleteFileW(staged.c_str());

    // Cleanup the test root. The path was created under GetTempPathW and is
    // never a reparse point.
    Check(pinyin_file_ops::DeleteTreeImmediate(root, &failures),
          "cleanup test root");

    if (g_failures != 0) {
        std::fprintf(stderr, "%d file operation test(s) failed.\n", g_failures);
        return 1;
    }
    std::printf("PASS: file operations\n");
    return 0;
}

