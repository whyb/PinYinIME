// test/test_imm32_ime.cpp - standalone x86 IMM32 test host.
//
// The test drives the real exported IME ABI with real HIMC objects and a real
// Windows EDIT control. It emulates the IMM32 host side by calling
// ImeProcessKey -> ImeToAsciiEx -> PostMessage(WM_IME_*), then verifies that
// Windows itself reads COMPOSITIONSTRING/CANDIDATEINFO and inserts the
// committed Chinese result into the EDIT control.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#include <immdev.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../shared/utf_utils.h"

namespace {

constexpr wchar_t kTestServiceReadyEvent[] = L"Local\\TestPinyinIME_ServiceReady";
constexpr wchar_t kTestServiceExe[] = L"test_service.exe";

int g_failures = 0;
std::wstring g_logPath;
HANDLE g_serviceProcess = nullptr;
std::wstring g_dictPath;

void AppendLogText(const std::string& text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
    if (g_logPath.empty()) return;
    HANDLE file = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
}

void LogLine(const char* format, ...) {
    char buffer[1024] = {};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer) - 2, format, args);
    va_end(args);
    std::strncat(buffer, "\n", sizeof(buffer) - std::strlen(buffer) - 1);
    AppendLogText(buffer);
}

void Expect(bool condition, const char* message) {
    if (condition) {
        LogLine("PASS: %s", message);
        return;
    }
    ++g_failures;
    LogLine("FAIL: %s", message);
}

bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ModuleDirectory() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    std::wstring value(path, length);
    const size_t slash = value.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash + 1);
}

std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    if (left.empty()) return right;
    std::wstring result = left;
    if (result.back() != L'\\' && result.back() != L'/') result.push_back(L'\\');
    result += right;
    return result;
}

void CleanupTestDataDirectory(const std::wstring& directory) {
    if (directory.empty()) return;
    DeleteFileW(JoinPath(directory, L"user.dict").c_str());
    DeleteFileW(JoinPath(directory, L"user.dict.lock").c_str());
    DeleteFileW(JoinPath(directory, L"settings.json").c_str());
    RemoveDirectoryW(JoinPath(directory, L"logs").c_str());
    RemoveDirectoryW(JoinPath(directory, L"cache").c_str());
    RemoveDirectoryW(directory.c_str());
}

struct TestDataDirectoryGuard {
    std::wstring directory;
    ~TestDataDirectoryGuard() { CleanupTestDataDirectory(directory); }
};

struct ImeApi {
    HMODULE module = nullptr;
    BOOL (WINAPI* inquire)(LPIMEINFO, LPTSTR, DWORD) = nullptr;
    BOOL (WINAPI* configure)(HKL, HWND, DWORD, LPVOID) = nullptr;
    DWORD (WINAPI* conversionList)(HIMC, LPCTSTR, LPCANDIDATELIST, DWORD, UINT) = nullptr;
    BOOL (WINAPI* destroy)(UINT) = nullptr;
    LRESULT (WINAPI* escape)(HIMC, UINT, LPVOID) = nullptr;
    BOOL (WINAPI* processKey)(HIMC, UINT, LPARAM, const LPBYTE) = nullptr;
    BOOL (WINAPI* select)(HIMC, BOOL) = nullptr;
    BOOL (WINAPI* setActiveContext)(HIMC, BOOL) = nullptr;
    UINT (WINAPI* toAsciiEx)(UINT, UINT, const LPBYTE, LPTRANSMSGLIST, UINT, HIMC) = nullptr;
    BOOL (WINAPI* notifyIme)(HIMC, DWORD, DWORD, DWORD) = nullptr;
    BOOL (WINAPI* registerWord)(LPCTSTR, DWORD, LPCTSTR) = nullptr;
    BOOL (WINAPI* unregisterWord)(LPCTSTR, DWORD, LPCTSTR) = nullptr;
    UINT (WINAPI* getRegisterWordStyle)(UINT, LPSTYLEBUF) = nullptr;
    UINT (WINAPI* enumRegisterWord)(REGISTERWORDENUMPROC, LPCTSTR, DWORD,
                                    LPCTSTR, LPVOID) = nullptr;
    BOOL (WINAPI* setCompositionString)(HIMC, DWORD, LPVOID, DWORD, LPVOID, DWORD) = nullptr;
    DWORD (WINAPI* getImeMenuItems)(HIMC, DWORD, DWORD, LPIMEMENUITEMINFOW, LPIMEMENUITEMINFOW, DWORD) = nullptr;
};

template <typename T>
T LoadImeProc(HMODULE module, const char* name) {
    return reinterpret_cast<T>(GetProcAddress(module, name));
}

bool LoadImeApi(const std::wstring& path, ImeApi& api) {
    api.module = LoadLibraryW(path.c_str());
    if (!api.module) {
        LogLine("LoadLibrary failed: %ls err=%lu", path.c_str(), GetLastError());
        return false;
    }
    api.inquire = LoadImeProc<decltype(api.inquire)>(api.module, "ImeInquire");
    api.configure = LoadImeProc<decltype(api.configure)>(api.module, "ImeConfigure");
    api.conversionList = LoadImeProc<decltype(api.conversionList)>(api.module, "ImeConversionList");
    api.destroy = LoadImeProc<decltype(api.destroy)>(api.module, "ImeDestroy");
    api.escape = LoadImeProc<decltype(api.escape)>(api.module, "ImeEscape");
    api.processKey = LoadImeProc<decltype(api.processKey)>(api.module, "ImeProcessKey");
    api.select = LoadImeProc<decltype(api.select)>(api.module, "ImeSelect");
    api.setActiveContext = LoadImeProc<decltype(api.setActiveContext)>(api.module, "ImeSetActiveContext");
    api.toAsciiEx = LoadImeProc<decltype(api.toAsciiEx)>(api.module, "ImeToAsciiEx");
    api.notifyIme = LoadImeProc<decltype(api.notifyIme)>(api.module, "NotifyIME");
    api.registerWord = LoadImeProc<decltype(api.registerWord)>(api.module, "ImeRegisterWord");
    api.unregisterWord = LoadImeProc<decltype(api.unregisterWord)>(api.module, "ImeUnregisterWord");
    api.getRegisterWordStyle = LoadImeProc<decltype(api.getRegisterWordStyle)>(api.module, "ImeGetRegisterWordStyle");
    api.enumRegisterWord = LoadImeProc<decltype(api.enumRegisterWord)>(api.module, "ImeEnumRegisterWord");
    api.setCompositionString = LoadImeProc<decltype(api.setCompositionString)>(api.module, "ImeSetCompositionString");
    api.getImeMenuItems = LoadImeProc<decltype(api.getImeMenuItems)>(api.module, "ImeGetImeMenuItems");
    return api.inquire && api.destroy && api.escape && api.processKey &&
           api.select && api.setActiveContext && api.toAsciiEx && api.notifyIme;
}

void PumpMessages() {
    MSG message = {};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

bool WaitForServiceReady(DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    do {
        HANDLE event = OpenEventW(SYNCHRONIZE, FALSE, kTestServiceReadyEvent);
        if (event) {
            const DWORD wait = WaitForSingleObject(event, 0);
            CloseHandle(event);
            if (wait == WAIT_OBJECT_0) return true;
        }
        if (g_serviceProcess) {
            DWORD exitCode = STILL_ACTIVE;
            if (GetExitCodeProcess(g_serviceProcess, &exitCode) && exitCode != STILL_ACTIVE) {
                return false;
            }
        }
        Sleep(50);
    } while (GetTickCount64() < deadline);
    return false;
}

void TerminateProcessesNamed(const wchar_t* executableName) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok;
         ok = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, executableName) != 0) continue;
        HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                                     entry.th32ProcessID);
        if (!process) continue;
        TerminateProcess(process, 0);
        WaitForSingleObject(process, 2000);
        CloseHandle(process);
    }
    CloseHandle(snapshot);
}

void StopTestService() {
    if (!g_serviceProcess) {
        LogLine("StopTestService: no owned service handle");
        return;
    }
    const DWORD pid = GetProcessId(g_serviceProcess);
    const BOOL terminated = TerminateProcess(g_serviceProcess, 0);
    const DWORD terminateError = GetLastError();
    const DWORD wait = WaitForSingleObject(g_serviceProcess, 3000);
    DWORD exitCode = 0;
    GetExitCodeProcess(g_serviceProcess, &exitCode);
    LogLine("StopTestService: pid=%lu terminate=%d err=%lu wait=%lu exit=%lu",
            static_cast<unsigned long>(pid), terminated ? 1 : 0,
            static_cast<unsigned long>(terminateError),
            static_cast<unsigned long>(wait),
            static_cast<unsigned long>(exitCode));
    CloseHandle(g_serviceProcess);
    g_serviceProcess = nullptr;
    Sleep(150);
}

bool StartTestService(const std::wstring& directory) {
    const std::wstring servicePath = JoinPath(directory, kTestServiceExe);
    if (!FileExists(servicePath)) {
        LogLine("test_service.exe not found at %ls", servicePath.c_str());
        return false;
    }
    std::wstring commandLine = L"\"" + servicePath + L"\"";
    if (!g_dictPath.empty()) {
        commandLine += L" \"" + g_dictPath + L"\"";
    }
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    const BOOL created = CreateProcessW(
        servicePath.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, directory.c_str(), &startup, &process);
    if (!created) {
        LogLine("CreateProcess(test_service) failed err=%lu", GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    g_serviceProcess = process.hProcess;
    if (!WaitForServiceReady(8000)) {
        LogLine("test_service did not become ready");
        StopTestService();
        return false;
    }
    LogLine("test_service ready (pid=%lu)", static_cast<unsigned long>(process.dwProcessId));
    return true;
}

} // namespace
namespace {

constexpr wchar_t kHostWindowClass[] = L"PinyinImm32TestTopWindow";
constexpr wchar_t kHostWindowTitle[] = L"PinyinIME IMM32 Test Host";

struct ImeHost {
    ImeApi* api = nullptr;
    HWND top = nullptr;
    HWND edit = nullptr;
    HIMC himc = nullptr;
    HIMC previousContext = nullptr;
    WNDPROC originalEditProc = nullptr;
    int startMessages = 0;
    int compositionMessages = 0;
    int resultMessages = 0;
    int endMessages = 0;
    int openCandidateMessages = 0;
    int changeCandidateMessages = 0;
    int closeCandidateMessages = 0;
    int setCandidatePosMessages = 0;
};

LRESULT CALLBACK HostTopWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* host = reinterpret_cast<ImeHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (host) {
        if (message == WM_IME_STARTCOMPOSITION) ++host->startMessages;
        if (message == WM_IME_ENDCOMPOSITION) ++host->endMessages;
        if (message == WM_IME_COMPOSITION) {
            ++host->compositionMessages;
            if ((lParam & GCS_RESULTSTR) != 0) ++host->resultMessages;
        }
        if (message == WM_IME_NOTIFY) {
            if (wParam == IMN_OPENCANDIDATE) ++host->openCandidateMessages;
            if (wParam == IMN_CHANGECANDIDATE) ++host->changeCandidateMessages;
            if (wParam == IMN_CLOSECANDIDATE) ++host->closeCandidateMessages;
            if (wParam == IMN_SETCANDIDATEPOS) ++host->setCandidatePosMessages;
        }
    }
    if (host && host->originalEditProc) {
        return CallWindowProcW(host->originalEditProc, hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void EnsureHostWindowClass(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HostTopWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kHostWindowClass;
    if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        registered = true;
    }
}

bool CreateHost(ImeApi& api, ImeHost& host, const wchar_t* title) {
    host = {};
    host.api = &api;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    EnsureHostWindowClass(instance);
    host.top = CreateWindowExW(0, kHostWindowClass, title, WS_OVERLAPPEDWINDOW,
                               50, 50, 560, 360, nullptr, nullptr, instance, nullptr);
    if (!host.top) return false;
    host.edit = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE |
            ES_AUTOVSCROLL | ES_NOHIDESEL | ES_LEFT,
        10, 10, 520, 280, host.top, nullptr, instance, nullptr);
    if (!host.edit) {
        DestroyWindow(host.top);
        host.top = nullptr;
        return false;
    }
    ShowWindow(host.top, SW_SHOW);
    SetFocus(host.edit);

    host.himc = ImmCreateContext();
    if (!host.himc) {
        DestroyWindow(host.top);
        host.top = nullptr;
        host.edit = nullptr;
        return false;
    }
    host.previousContext = ImmAssociateContext(host.edit, host.himc);
    const HIMC observed = ImmGetContext(host.edit);
    if (observed != host.himc) {
        if (observed) ImmReleaseContext(host.edit, observed);
        return false;
    }
    ImmReleaseContext(host.edit, observed);

    SetWindowLongPtrW(host.edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&host));
    host.originalEditProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(host.edit, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(EditSubclassProc)));

    if (!api.select(host.himc, TRUE)) return false;
    if (!api.setActiveContext(host.himc, TRUE)) return false;
    PumpMessages();
    return true;
}

void DestroyHost(ImeHost& host) {
    if (host.edit && host.originalEditProc) {
        SetWindowLongPtrW(host.edit, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(host.originalEditProc));
        SetWindowLongPtrW(host.edit, GWLP_USERDATA, 0);
    }
    if (host.himc && host.api) {
        host.api->setActiveContext(host.himc, FALSE);
        host.api->select(host.himc, FALSE);
        PumpMessages();
    }
    if (host.edit && host.himc) {
        ImmAssociateContext(host.edit, host.previousContext);
    }
    if (host.himc) {
        ImmDestroyContext(host.himc);
    }
    if (host.top) DestroyWindow(host.top);
    host = {};
}

void ResetHostMessages(ImeHost& host) {
    host.startMessages = 0;
    host.compositionMessages = 0;
    host.resultMessages = 0;
    host.endMessages = 0;
    host.openCandidateMessages = 0;
    host.changeCandidateMessages = 0;
    host.closeCandidateMessages = 0;
    host.setCandidatePosMessages = 0;
}

bool FeedKey(ImeHost& host, UINT vKey, const BYTE* keyState = nullptr,
             bool requireAccepted = true) {
    BYTE state[256] = {};
    if (keyState) std::memcpy(state, keyState, sizeof(state));
    const BOOL accepted = host.api->processKey(host.himc, vKey, 0, state);
    if (!accepted) {
        if (requireAccepted) {
            LogLine("FAIL: ImeProcessKey rejected vk=0x%02X", vKey);
            ++g_failures;
        }
        return false;
    }

    alignas(8) BYTE storage[sizeof(TRANSMSGLIST) + sizeof(TRANSMSG) * 15] = {};
    auto* buffer = reinterpret_cast<LPTRANSMSGLIST>(storage);
    buffer->uMsgCount = 16;
    const UINT scanCode = MapVirtualKeyW(vKey, MAPVK_VK_TO_VSC);
    const UINT count = host.api->toAsciiEx(vKey, scanCode, state, buffer, 0, host.himc);
    Expect(count <= 16, "ImeToAsciiEx stays within TRANSMSGLIST capacity");
    Expect(buffer->uMsgCount == count,
           "ImeToAsciiEx sets TRANSMSGLIST.uMsgCount to return count");
    const UINT postCount = std::min<UINT>(count, 16);
    for (UINT i = 0; i < postCount; ++i) {
        PostMessageW(host.edit, buffer->TransMsg[i].message,
                     buffer->TransMsg[i].wParam, buffer->TransMsg[i].lParam);
    }
    PumpMessages();
    return true;
}

void FeedAsciiString(ImeHost& host, const char* text) {
    for (const char* p = text; *p; ++p) {
        const char ch = (*p >= 'A' && *p <= 'Z') ? static_cast<char>(*p - 'A' + 'a') : *p;
        if (ch >= 'a' && ch <= 'z') {
            FeedKey(host, static_cast<UINT>(ch - 'a' + 'A'));
        } else if (ch == '\'') {
            FeedKey(host, VK_OEM_7);
        }
    }
}

std::wstring GetCompositionStringWide(HIMC himc, DWORD index) {
    const LONG bytes = ImmGetCompositionStringW(himc, index, nullptr, 0);
    if (bytes <= 0) return {};
    std::vector<wchar_t> buffer(static_cast<size_t>(bytes) / sizeof(wchar_t) + 1, L'\0');
    const LONG copied = ImmGetCompositionStringW(
        himc, index, buffer.data(), static_cast<DWORD>(bytes));
    if (copied <= 0) return {};
    const size_t chars = std::min<size_t>(static_cast<size_t>(copied) / sizeof(wchar_t),
                                          buffer.size());
    return std::wstring(buffer.data(), chars);
}

std::vector<BYTE> GetCompositionBytes(HIMC himc, DWORD index) {
    const LONG bytes = ImmGetCompositionStringW(himc, index, nullptr, 0);
    if (bytes <= 0) return {};
    std::vector<BYTE> buffer(static_cast<size_t>(bytes), 0);
    const LONG copied = ImmGetCompositionStringW(
        himc, index, buffer.data(), static_cast<DWORD>(bytes));
    if (copied <= 0) return {};
    buffer.resize(std::min<size_t>(static_cast<size_t>(copied), buffer.size()));
    return buffer;
}

struct CandidateListData {
    std::vector<std::wstring> items;
    DWORD listSize = 0;
    DWORD count = 0;
    DWORD selection = 0;
    DWORD pageStart = 0;
    DWORD pageSize = 0;
};

bool ReadCandidateList(HIMC himc, CandidateListData& output) {
    output = {};
    DWORD listCount = 0;
    const DWORD totalBytes = ImmGetCandidateListCountW(himc, &listCount);
    if (listCount == 0 || totalBytes == 0) return false;

    const DWORD bytes = ImmGetCandidateListW(himc, 0, nullptr, 0);
    if (bytes == 0) return false;
    std::vector<BYTE> buffer(bytes, 0);
    const DWORD copied = ImmGetCandidateListW(
        himc, 0, reinterpret_cast<LPCANDIDATELIST>(buffer.data()), bytes);
    if (copied == 0 || copied > bytes) return false;

    const auto* list = reinterpret_cast<const CANDIDATELIST*>(buffer.data());
    if (list->dwSize > bytes || list->dwCount > 4096) return false;
    const size_t headerSize =
        offsetof(CANDIDATELIST, dwOffset) + list->dwCount * sizeof(DWORD);
    if (headerSize > list->dwSize) return false;

    output.listSize = list->dwSize;
    output.count = list->dwCount;
    output.selection = list->dwSelection;
    output.pageStart = list->dwPageStart;
    output.pageSize = list->dwPageSize;
    output.items.reserve(list->dwCount);
    for (DWORD i = 0; i < list->dwCount; ++i) {
        const DWORD offset = list->dwOffset[i];
        if (offset < headerSize || offset + sizeof(wchar_t) > list->dwSize) return false;
        const wchar_t* text = reinterpret_cast<const wchar_t*>(buffer.data() + offset);
        const size_t maxChars = (list->dwSize - offset) / sizeof(wchar_t);
        size_t length = 0;
        while (length < maxChars && text[length] != L'\0') ++length;
        if (length == maxChars) return false;
        output.items.emplace_back(text, length);
    }
    return true;
}

std::wstring GetEditText(HWND edit) {
    const int length = GetWindowTextLengthW(edit);
    if (length <= 0) return {};
    std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(edit, buffer.data(), length + 1);
    if (copied <= 0) return {};
    return std::wstring(buffer.data(), static_cast<size_t>(copied));
}

void ClearEditText(HWND edit) {
    SetWindowTextW(edit, L"");
    PumpMessages();
}

bool ContainsCjk(const std::wstring& text) {
    for (wchar_t ch : text) {
        if (ch >= 0x3400 && ch <= 0x9FFF) return true;
    }
    return false;
}

} // namespace
int wmain(int argc, wchar_t** argv) {
    std::wstring exeDir = ModuleDirectory();
    std::wstring imePath = JoinPath(exeDir, L"PinyinIMEIMMx86.ime");
    std::wstring serviceDir = exeDir;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--ime") == 0 && i + 1 < argc) {
            imePath = argv[++i];
        } else if (wcscmp(argv[i], L"--dict") == 0 && i + 1 < argc) {
            g_dictPath = argv[++i];
        } else if (wcscmp(argv[i], L"--log") == 0 && i + 1 < argc) {
            g_logPath = argv[++i];
        } else if (wcscmp(argv[i], L"--service-dir") == 0 && i + 1 < argc) {
            serviceDir = argv[++i];
        }
    }
    if (!exeDir.empty() && exeDir.back() == L'\\') exeDir.pop_back();

    // The IME and the test service must use isolated Local\ test IPC and a
    // per-run data directory; production IPC and the user's real user.dict are
    // never touched by this test.
    wchar_t tempRoot[MAX_PATH] = {};
    GetTempPathW(static_cast<DWORD>(std::size(tempRoot)), tempRoot);
    const std::wstring testDataDir = std::wstring(tempRoot) +
        L"PinyinIME_IMM32_Test_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(testDataDir.c_str(), nullptr);
    TestDataDirectoryGuard dataDirectoryGuard{testDataDir};
    SetEnvironmentVariableW(L"PINYINIME_DATA_DIR", testDataDir.c_str());
    SetEnvironmentVariableW(L"PINYINIME_USE_TEST_IPC", L"1");
    SetEnvironmentVariableW(L"PINYINIME_IMM32_TRACE", L"1");
    if (!g_logPath.empty()) {
        SetEnvironmentVariableW(L"PINYINIME_IMM32_LOG", g_logPath.c_str());
    }
    LogLine("=== PinyinIME IMM32 standalone test ===");
    LogLine("ime=%ls", imePath.c_str());
    LogLine("service_dir=%ls", serviceDir.c_str());

    // Make the test deterministic: only the test_service.exe owned by this
    // process is used, so the IPC disconnect/recovery check is real.
    TerminateProcessesNamed(kTestServiceExe);
    Sleep(200);
    const bool serviceStarted = StartTestService(serviceDir);
    Expect(serviceStarted, "isolated test dict service started");
    if (!serviceStarted) {
        LogLine("SUMMARY: failures=%d (service startup failed)", g_failures);
        return 1;
    }

    ImeApi api;
    const bool apiLoaded = LoadImeApi(imePath, api);
    Expect(apiLoaded, "PinyinIMEIMMx86.ime loads and exports the IME ABI");
    Expect(apiLoaded && api.getImeMenuItems != nullptr,
           "ImeGetImeMenuItems export is present for IMM32 loaders");
    if (!apiLoaded) {
        StopTestService();
        LogLine("SUMMARY: failures=%d (DLL/export failure)", g_failures);
        return 1;
    }

    IMEINFO info = {};
    wchar_t uiClass[IME_UI_CLASS_NAME_SIZE] = {};
    Expect(api.inquire(&info, uiClass, 0) == TRUE, "ImeInquire succeeds");
    Expect((info.fdwProperty & IME_PROP_UNICODE) != 0,
           "ImeInquire advertises IME_PROP_UNICODE");
    Expect((info.fdwProperty & IME_PROP_SPECIAL_UI) == 0,
           "ImeInquire leaves candidate UI optional (no SPECIAL_UI)");
    Expect(uiClass[0] != L'\0', "ImeInquire returns a UI class name");

    {
        const unsigned char ascii[] = {'a', 'b', 'c'};
        Expect(utf8CharacterIndexToByteOffset(
                   ascii, 3, 0) == 0 &&
                   utf8CharacterIndexToByteOffset(
                       ascii, 3, 1) == 1 &&
                   utf8CharacterIndexToByteOffset(
                       ascii, 3, 3) == 3,
               "UTF-8 cursor conversion preserves ASCII byte offsets");
        const unsigned char chinese[] = {0xE6, 0x8A, 0x93, 0xE5, 0x9D, 0x91};
        Expect(utf8CharacterIndexToByteOffset(
                   chinese, 6, 1) == 3 &&
                   utf8CharacterIndexToByteOffset(
                       chinese, 6, 2) == 6 &&
                   utf8CharacterIndexToByteOffset(
                       chinese, 6, 99) == 6,
               "UTF-8 cursor conversion maps Chinese character indices to UTF-8 bytes");
        const unsigned char mixed[] = {
            'a', 0xE6, 0x8A, 0x93, 'b'};
        Expect(utf8CharacterIndexToByteOffset(
                   mixed, 5, 1) == 1 &&
                   utf8CharacterIndexToByteOffset(
                       mixed, 5, 2) == 4 &&
                   utf8CharacterIndexToByteOffset(
                       mixed, 5, 3) == 5,
               "UTF-8 cursor conversion handles mixed ASCII and CJK text");
    }

    ImeHost host;
    const bool hostCreated = CreateHost(api, host, L"imm32 test host A");
    Expect(hostCreated, "real EDIT host and HIMC created");
    if (!hostCreated) {
        api.destroy(0);
        FreeLibrary(api.module);
        StopTestService();
        LogLine("SUMMARY: failures=%d (host creation failure)", g_failures);
        return 1;
    }
    Expect(ImmGetOpenStatus(host.himc) != FALSE, "IME open status is enabled");

    BYTE ctrlState[256] = {};
    ctrlState[VK_CONTROL] = 0x80;
    Expect(api.processKey(host.himc, 'A', 0, ctrlState) == FALSE,
           "ImeProcessKey ignores Ctrl+letter");
    BYTE winState[256] = {};
    winState[VK_LWIN] = 0x80;
    Expect(api.processKey(host.himc, 'A', 0, winState) == FALSE,
           "ImeProcessKey ignores Win+letter");
    BYTE altState[256] = {};
    altState[VK_MENU] = 0x80;
    Expect(api.processKey(host.himc, 'A', 0, altState) == FALSE,
           "ImeProcessKey ignores Alt+letter");
    BYTE capsState[256] = {};
    capsState[VK_CAPITAL] = 1;
    Expect(api.processKey(host.himc, 'A', 0, capsState) == FALSE,
           "ImeProcessKey ignores CapsLock letters");
    BYTE emptyState[256] = {};
    Expect(api.processKey(host.himc, 'N', 0, emptyState) == TRUE,
           "ImeProcessKey accepts N in Chinese mode");

    ClearEditText(host.edit);
    ResetHostMessages(host);
    FeedAsciiString(host, "nihao");

    const std::wstring composition =
        GetCompositionStringWide(host.himc, GCS_COMPSTR);
    Expect(!composition.empty(), "GCS_COMPSTR populated during pinyin input");
    Expect(composition.find(L"ni") != std::wstring::npos &&
               composition.find(L"hao") != std::wstring::npos,
           "composition contains the typed pinyin segments");
    const std::vector<BYTE> attrs =
        GetCompositionBytes(host.himc, GCS_COMPATTR);
    Expect(attrs.size() == composition.size(),
           "GCS_COMPATTR has one BYTE per composition WCHAR");
    const std::vector<BYTE> clauses =
        GetCompositionBytes(host.himc, GCS_COMPCLAUSE);
    Expect(clauses.size() >= 2 * sizeof(DWORD) &&
               clauses.size() % sizeof(DWORD) == 0,
           "GCS_COMPCLAUSE is a valid DWORD boundary array");
    const LONG cursorAtEnd = ImmGetCompositionStringW(
        host.himc, GCS_CURSORPOS, nullptr, 0);
    Expect(cursorAtEnd == static_cast<LONG>(composition.size()),
           "GCS_CURSORPOS starts at the composition end");
    Expect(host.startMessages > 0, "WM_IME_STARTCOMPOSITION delivered");
    Expect(host.compositionMessages > 0, "WM_IME_COMPOSITION delivered");

    CandidateListData firstCandidates;
    const bool firstListOk = ReadCandidateList(host.himc, firstCandidates);
    Expect(firstListOk, "CANDIDATELIST readable through ImmGetCandidateListW");
    Expect(firstListOk && firstCandidates.count > 0,
           "candidate list is populated from the shared PinyinEngine");
    Expect(firstListOk && firstCandidates.selection >= firstCandidates.pageStart &&
               firstCandidates.selection <
                   firstCandidates.pageStart + firstCandidates.pageSize,
           "CANDIDATELIST global selection lies on the current page");
    Expect(firstListOk && !firstCandidates.items.empty() &&
               ContainsCjk(firstCandidates.items.front()),
           "first candidate is Chinese text from the real dictionary service");
    Expect(host.setCandidatePosMessages > 0,
           "IMN_SETCANDIDATEPOS delivered for candidate list 0");
    CANDIDATEFORM candidateForm = {};
    Expect(ImmGetCandidateWindow(host.himc, 0, &candidateForm) &&
               candidateForm.dwIndex == 0,
           "candidate form 0 is present in the HIMC");
    const std::wstring expectedFirst =
        firstCandidates.items.empty() ? std::wstring() : firstCandidates.items.front();
    Expect(GetEditText(host.edit).empty(),
           "EDIT control has no committed text during composition");

    ResetHostMessages(host);
    FeedKey(host, VK_SPACE);
    const std::wstring committedFirst = GetEditText(host.edit);
    Expect(committedFirst == expectedFirst,
           "Space commits the selected Chinese candidate into the EDIT control");
    Expect(ContainsCjk(committedFirst),
           "committed EDIT text contains real Chinese characters");
    Expect(host.resultMessages > 0, "WM_IME_COMPOSITION with GCS_RESULTSTR delivered");
    Expect(host.endMessages > 0, "WM_IME_ENDCOMPOSITION delivered after commit");
    Expect(GetCompositionStringWide(host.himc, GCS_COMPSTR).empty(),
           "composition string is empty after commit");
    const std::wstring resultString =
        GetCompositionStringWide(host.himc, GCS_RESULTSTR);
    Expect(resultString == expectedFirst,
           "GCS_RESULTSTR in HIMC matches the single committed result");
    const LONG resultBytes = ImmGetCompositionStringW(
        host.himc, GCS_RESULTSTR, nullptr, 0);
    Expect(resultBytes == static_cast<LONG>(expectedFirst.size() * sizeof(wchar_t)),
           "GCS_RESULTSTR length is returned in bytes for Unicode");

    // Candidate selection using a numeric key.
    ClearEditText(host.edit);
    ResetHostMessages(host);
    FeedAsciiString(host, "shi");
    CandidateListData shiCandidates;
    Expect(ReadCandidateList(host.himc, shiCandidates) &&
               shiCandidates.items.size() >= 2,
           "shi produces at least two candidates");
    if (shiCandidates.items.size() >= 2) {
        const std::wstring expectedSecond = shiCandidates.items[1];
        FeedKey(host, '2');
        const std::wstring selectedSecond = GetEditText(host.edit);
        Expect(selectedSecond == expectedSecond,
               "numeric key selects the indexed global candidate and inserts it");
    } else {
        FeedKey(host, VK_ESCAPE);
    }

    LogLine("normal input, composition and candidate selection checks complete");
    // Candidate paging and selection navigation.
    ClearEditText(host.edit);
    ResetHostMessages(host);
    FeedAsciiString(host, "shi");
    CandidateListData pageBefore;
    const bool pageBeforeOk = ReadCandidateList(host.himc, pageBefore);
    Expect(pageBeforeOk && pageBefore.count > pageBefore.pageSize,
           "shi exposes more candidates than one page");
    if (pageBeforeOk && pageBefore.count > pageBefore.pageSize) {
        const DWORD oldStart = pageBefore.pageStart;
        FeedKey(host, VK_NEXT);
        CandidateListData pageAfter;
        const bool pageAfterOk = ReadCandidateList(host.himc, pageAfter);
        Expect(pageAfterOk && pageAfter.pageStart > oldStart,
               "VK_NEXT advances CANDIDATELIST.dwPageStart");
        Expect(pageAfterOk && pageAfter.selection >= pageAfter.pageStart &&
                   pageAfter.selection < pageAfter.pageStart + pageAfter.pageSize,
               "selection follows the new page after paging");
        Expect(host.changeCandidateMessages > 0,
               "IMN_CHANGECANDIDATE delivered on page change");
        FeedKey(host, VK_PRIOR);
        CandidateListData pageBack;
        Expect(ReadCandidateList(host.himc, pageBack) &&
                   pageBack.pageStart == oldStart,
               "VK_PRIOR returns to the first candidate page");
        FeedKey(host, VK_DOWN);
        CandidateListData movedSelection;
        Expect(ReadCandidateList(host.himc, movedSelection) &&
                   movedSelection.selection != pageBack.selection,
               "VK_DOWN moves the global candidate selection");
    }
    FeedKey(host, VK_ESCAPE);
    Expect(GetCompositionStringWide(host.himc, GCS_COMPSTR).empty(),
           "Escape clears the composition string");
    CandidateListData afterEscape;
    Expect(!ReadCandidateList(host.himc, afterEscape),
           "Escape closes the candidate list");
    Expect(GetEditText(host.edit).empty(),
           "Escape does not commit text to the EDIT control");

    // Composition cursor movement.
    ClearEditText(host.edit);
    FeedAsciiString(host, "nihao");
    const std::wstring cursorComposition =
        GetCompositionStringWide(host.himc, GCS_COMPSTR);
    const LONG cursorBeforeLeft = ImmGetCompositionStringW(
        host.himc, GCS_CURSORPOS, nullptr, 0);
    FeedKey(host, VK_LEFT);
    const LONG cursorAfterLeft = ImmGetCompositionStringW(
        host.himc, GCS_CURSORPOS, nullptr, 0);
    Expect(cursorAfterLeft < cursorBeforeLeft,
           "VK_LEFT updates GCS_CURSORPOS through HIMC");
    FeedKey(host, VK_RIGHT);
    const LONG cursorAfterRight = ImmGetCompositionStringW(
        host.himc, GCS_CURSORPOS, nullptr, 0);
    Expect(cursorAfterRight == cursorBeforeLeft &&
               cursorAfterRight == static_cast<LONG>(cursorComposition.size()),
           "VK_RIGHT restores the composition cursor to the end");
    FeedKey(host, VK_ESCAPE);

    // Host-owned composition replacement (SCS_SETSTR) is implemented for
    // pinyin input and rejects arbitrary converted text without partial state.
    ClearEditText(host.edit);
    const wchar_t hostComposition[] = L"ni'hao";
    Expect(api.setCompositionString(
               host.himc, SCS_SETSTR,
               const_cast<wchar_t*>(hostComposition), 6, nullptr, 0) == TRUE,
           "ImeSetCompositionString(SCS_SETSTR) accepts pinyin composition");
    PumpMessages();
    const std::wstring hostCompositionResult =
        GetCompositionStringWide(host.himc, GCS_COMPSTR);
    Expect(hostCompositionResult.find(L"ni") != std::wstring::npos &&
               hostCompositionResult.find(L"hao") != std::wstring::npos,
           "SCS_SETSTR composition is reflected in HIMC");
    const wchar_t convertedText[] = L"你好";
    Expect(api.setCompositionString(
               host.himc, SCS_SETSTR,
               const_cast<wchar_t*>(convertedText), 2, nullptr, 0) == FALSE,
           "SCS_SETSTR rejects non-pinyin converted text");
    FeedKey(host, VK_ESCAPE);

    // Focus loss cancels an in-progress composition.
    ClearEditText(host.edit);
    FeedAsciiString(host, "ni");
    ResetHostMessages(host);
    Expect(api.setActiveContext(host.himc, FALSE) == TRUE,
           "ImeSetActiveContext(FALSE) succeeds");
    PumpMessages();
    Expect(GetCompositionStringWide(host.himc, GCS_COMPSTR).empty(),
           "focus loss cancels the active composition");
    Expect(host.endMessages > 0, "focus loss delivers WM_IME_ENDCOMPOSITION");
    CandidateListData afterFocusLoss;
    Expect(!ReadCandidateList(host.himc, afterFocusLoss),
           "focus loss closes the candidate list");
    Expect(api.setActiveContext(host.himc, TRUE) == TRUE,
           "ImeSetActiveContext(TRUE) restores focus");

    // IME deactivation and re-selection.
    ClearEditText(host.edit);
    FeedAsciiString(host, "hao");
    ResetHostMessages(host);
    Expect(api.select(host.himc, FALSE) == TRUE, "ImeSelect(FALSE) succeeds");
    PumpMessages();
    Expect(ImmGetOpenStatus(host.himc) == FALSE,
           "ImmGetOpenStatus is false after ImeSelect(FALSE)");
    Expect(GetCompositionStringWide(host.himc, GCS_COMPSTR).empty(),
           "ImeSelect(FALSE) clears composition data");
    Expect(host.endMessages > 0, "ImeSelect(FALSE) ends composition cleanly");
    Expect(api.select(host.himc, TRUE) == TRUE, "ImeSelect(TRUE) re-selects IME");
    Expect(api.setActiveContext(host.himc, TRUE) == TRUE,
           "IME re-selection restores active context");
    PumpMessages();
    Expect(ImmGetOpenStatus(host.himc) != FALSE,
           "ImmGetOpenStatus is true after re-selection");

    // Two HIMC instances must keep completely independent composition state.
    ImeHost hostB;
    const bool hostBCreated = CreateHost(api, hostB, L"imm32 test host B");
    Expect(hostBCreated, "second isolated HIMC context created");
    if (hostBCreated) {
        ClearEditText(host.edit);
        ClearEditText(hostB.edit);
        FeedAsciiString(host, "ni");
        FeedAsciiString(hostB, "hao");
        const std::wstring compA = GetCompositionStringWide(host.himc, GCS_COMPSTR);
        const std::wstring compB = GetCompositionStringWide(hostB.himc, GCS_COMPSTR);
        Expect(!compA.empty() && !compB.empty() && compA != compB,
               "two HIMC contexts maintain independent composition strings");
        Expect(compA.find(L"ni") != std::wstring::npos &&
                   compB.find(L"hao") != std::wstring::npos,
               "each HIMC composition contains only its own pinyin");
        CandidateListData candidatesA;
        CandidateListData candidatesB;
        Expect(ReadCandidateList(host.himc, candidatesA) &&
                   ReadCandidateList(hostB.himc, candidatesB) &&
                   !candidatesA.items.empty() && !candidatesB.items.empty(),
               "each HIMC has its own populated candidate list");
        FeedKey(host, VK_ESCAPE);
        FeedKey(hostB, VK_ESCAPE);
        DestroyHost(hostB);
    }

    // Multiple back-to-back compositions in one HIMC.
    ClearEditText(host.edit);
    FeedAsciiString(host, "nihao");
    FeedKey(host, VK_SPACE);
    const std::wstring consecutiveOne = GetEditText(host.edit);
    FeedAsciiString(host, "zhongguo");
    FeedKey(host, VK_SPACE);
    const std::wstring consecutiveTwo = GetEditText(host.edit);
    Expect(ContainsCjk(consecutiveOne) && ContainsCjk(consecutiveTwo),
           "two consecutive compositions both produce Chinese text");
    Expect(consecutiveTwo.size() > consecutiveOne.size() &&
               consecutiveTwo.compare(0, consecutiveOne.size(), consecutiveOne) == 0,
           "second result appends after the first without duplicating it");
    // IPC disconnect: the old connected client must keep composing and commit
    // raw pinyin when the service disappears, never freeze or crash.
    StopTestService();
    ClearEditText(host.edit);
    FeedAsciiString(host, "qinghua");
    const std::wstring offlineComposition =
        GetCompositionStringWide(host.himc, GCS_COMPSTR);
    Expect(!offlineComposition.empty(),
           "composition remains usable while the dictionary service is down");
    CandidateListData offlineCandidates;
    const bool offlineHasList = ReadCandidateList(host.himc, offlineCandidates);
    const bool offlineOnlyRawFallback =
        !offlineHasList ||
        (offlineCandidates.items.size() == 1 &&
         offlineCandidates.items.front() == L"qinghua" &&
         !ContainsCjk(offlineCandidates.items.front()));
    Expect(offlineOnlyRawFallback,
           "dictionary outage yields only raw pinyin fallback, never stale Chinese candidates");
    FeedKey(host, VK_SPACE);
    Expect(GetEditText(host.edit) == L"qinghua",
           "Space falls back to raw pinyin when the dictionary service is down");

    // IPC recovery: restart the isolated test service and drive the same
    // previously connected IpcClient until its reconnect path succeeds.
    const bool restarted = StartTestService(serviceDir);
    Expect(restarted, "isolated test dict service restarted");
    bool recovered = false;
    std::wstring expectedRecovered;
    if (restarted) {
        Sleep(1200);
        for (int attempt = 0; attempt < 8 && !recovered; ++attempt) {
            ClearEditText(host.edit);
            FeedAsciiString(host, "pengyou");
            CandidateListData recoveredCandidates;
            if (ReadCandidateList(host.himc, recoveredCandidates) &&
                !recoveredCandidates.items.empty() &&
                ContainsCjk(recoveredCandidates.items.front())) {
                expectedRecovered = recoveredCandidates.items.front();
                FeedKey(host, VK_SPACE);
                Expect(GetEditText(host.edit) == expectedRecovered,
                       "recovered IPC commits a Chinese candidate into the EDIT control");
                recovered = true;
                break;
            }
            FeedKey(host, VK_ESCAPE);
            Sleep(300);
        }
    }
    Expect(recovered,
           "existing HIMC recovers IPC after dictionary service restart");

    // Clean up contexts and unload the independent .ime module.
    DestroyHost(host);
    api.destroy(0);
    const BOOL unloaded = FreeLibrary(api.module);
    Expect(unloaded == TRUE, "PinyinIMEIMMx86.ime unloads cleanly with FreeLibrary");
    StopTestService();

    LogLine("=== SUMMARY: failures=%d ===", g_failures);
    return g_failures == 0 ? 0 : 1;
}
