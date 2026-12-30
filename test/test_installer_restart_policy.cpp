#include <windows.h>
#include <restartmanager.h>

#include <cstdio>

#include "installer_common.h"

using namespace installer;

namespace {

bool Check(bool condition, const char* message) {
    if (condition) {
        std::printf("PASS: %s\n", message);
        return true;
    }
    std::fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

}  // namespace

int wmain() {
    bool ok = true;
    ok &= Check(IsProductInstallerProcessPath(
                    L"C:\\Downloads\\PinyinIME-Setup-v0.1.6.exe"),
                "setup filename is recognized as a protected installer process");
    ok &= Check(IsProductInstallerProcessPath(
                    L"C:\\Program Files\\PinyinIME\\uninstaller.exe"),
                "uninstaller filename is recognized as protected");
    ok &= Check(!IsProductInstallerProcessPath(L"C:\\Windows\\explorer.exe"),
                "explorer is not treated as an installer process");

    const std::set<DWORD> protectedIds =
        CollectProtectedRestartManagerProcessIds();
    ok &= Check(protectedIds.count(GetCurrentProcessId()) != 0,
                "current installer process is protected from termination");

    RM_PROCESS_INFO self = {};
    self.Process.dwProcessId = GetCurrentProcessId();
    ok &= Check(TerminateRestartManagerProcess(self) ==
                    ProcessTerminationOutcome::Failed,
                "terminating the current installer is never reported as success");

    ok &= Check(RestartManagerSession::Resolution::DeferredReplacementRequired !=
                    RestartManagerSession::Resolution::Proceed,
                "deferred-replacement resolution is distinct");

    DeferredInstallerOptions parsed;
    std::wstring parseError;
    const std::wstring deferredCommand = BuildDeferredInstallerCommandLine(
        L"C:\\Downloads\\PinyinIME-Setup-v0.1.8.exe", 43210,
        L"C:\\Program Files\\极简 拼音\\", false, true);
    ok &= Check(ParseDeferredInstallerCommandLine(
                    deferredCommand, &parsed, &parseError) &&
                parsed.requested && parsed.waitPid == 43210 &&
                parsed.installDir == L"C:\\Program Files\\极简 拼音" &&
                !parsed.createStartMenu && parsed.createDesktop,
                "deferred handoff command line round-trips safely");

    DeferredInstallerOptions normal;
    ok &= Check(ParseDeferredInstallerCommandLine(
                    L"installer.exe --ui-preview-finish-reboot", &normal) &&
                !normal.requested,
                "normal installer command line is not treated as deferred mode");

    const std::vector<std::wstring> rawEntries = {
        L"*1\\??\\C:\\Windows\\Temp\\old.tmp", L"",
        L"\\??\\C:\\Program Files\\PinyinIME\\.pending\\v0.1.7\\PinyinIMETSFx64.dll",
        L"\\??\\C:\\Program Files\\PinyinIME\\PinyinIMETSFx64.dll",
        L"*1\\??\\C:\\Program Files\\PinyinIME\\old.dll", L""
    };
    std::vector<wchar_t> rawBuffer;
    for (const std::wstring& entry : rawEntries) {
        rawBuffer.insert(rawBuffer.end(), entry.begin(), entry.end());
        rawBuffer.push_back(L'\0');
    }
    rawBuffer.push_back(L'\0');
    const std::vector<std::wstring> parsedEntries =
        ParsePendingFileRenameOperations(rawBuffer.data(), rawBuffer.size());
    ok &= Check(parsedEntries.size() == 6 &&
                PendingFileRenameOperationsMatch(
                    parsedEntries, L"C:\\Program Files\\PinyinIME", true),
                "pending rename parser keeps entries after empty delete destinations");
    ok &= Check(PendingFileRenameOperationsMatch(
                    parsedEntries, L"C:\\Program Files\\PinyinIME\\old.dll", false) &&
                !PendingFileRenameOperationsMatch(
                    parsedEntries, L"C:\\Program Files\\PinyinIME2", true),
                "pending rename matcher handles Windows prefix markers and directory boundaries");

    if (ok) std::puts("installer restart policy tests passed");
    return ok ? 0 : 1;
}
