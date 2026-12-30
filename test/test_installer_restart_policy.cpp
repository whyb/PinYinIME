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

    ok &= Check(RestartManagerSession::Resolution::RebootRequiredBeforeInstall !=
                    RestartManagerSession::Resolution::Proceed,
                "reboot-before-install resolution is distinct");

    if (ok) std::puts("installer restart policy tests passed");
    return ok ? 0 : 1;
}
