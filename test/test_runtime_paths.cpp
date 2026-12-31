#include "../shared/runtime_paths.h"
#include "../shared/dictionary_version_stamp.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

}  // namespace

int wmain() {
    Check(pinyin_paths::GetPinyinVersionIdFromModuleDirectory(
              L"C:\\Program Files\\PinyinIME\\versions\\0.1.7-build123") ==
              L"0.1.7-build123",
          "installed version id parsed");
    Check(pinyin_paths::GetPinyinInstallRootFromVersionDirectory(
              L"C:\\Program Files\\PinyinIME\\versions\\0.1.7-build123") ==
              L"C:\\Program Files\\PinyinIME",
          "install root derived from version directory");
    Check(pinyin_paths::GetPinyinVersionIdFromModuleDirectory(
              L"D:\\codes\\InputMethod\\build\\Release").empty(),
          "development directory is not a version directory");

    const wchar_t* oldData = _wgetenv(L"PINYINIME_DATA_DIR");
    const wchar_t* oldDict = _wgetenv(L"PINYINIME_DICT_DIR");
    const std::wstring savedData = oldData != nullptr ? oldData : L"";
    const std::wstring savedDict = oldDict != nullptr ? oldDict : L"";
    _wputenv_s(L"PINYINIME_DATA_DIR", L"C:\\Temp\\PinyinData");
    _wputenv_s(L"PINYINIME_DICT_DIR", L"");
    Check(pinyin_dict::CurrentDictionaryVersionStamp() ==
              PinyinDictionaryVersionStamp(PINYINIME_VERSION),
          "installer and service share the same dictionary manifest stamp");

    Check(pinyin_paths::GetPinyinDictDirectoryForVersionW(L"0.1.7-build123") ==
              L"C:\\Temp\\PinyinData\\dict\\0.1.7-build123",
          "dictionary directory is scoped by version id");
    _wputenv_s(L"PINYINIME_DICT_DIR", L"C:\\Temp\\ExplicitDict");
    Check(pinyin_paths::GetPinyinDictDirectoryW() == L"C:\\Temp\\ExplicitDict",
          "explicit dictionary override wins");
    _wputenv_s(L"PINYINIME_DATA_DIR", savedData.c_str());
    _wputenv_s(L"PINYINIME_DICT_DIR", savedDict.c_str());

    if (g_failures != 0) {
        std::fprintf(stderr, "%d runtime path test(s) failed.\n", g_failures);
        return 1;
    }
    std::puts("PASS: runtime paths");
    return 0;
}
