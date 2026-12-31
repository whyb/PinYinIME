// test/test_service_manager_fake_service.cpp - minimal fake dictionary service
// used by test_service_manager to reproduce cross-token single-instance and
// process-stop edge cases.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

#include <cstdlib>
#include <string>

#include "shared/unique_handle.h"

namespace {

std::wstring EnvValue(const wchar_t* name) {
    wchar_t buffer[512] = {};
    const DWORD length = GetEnvironmentVariableW(name, buffer, 512);
    if (length == 0 || length >= 512) return {};
    return std::wstring(buffer, length);
}

PSECURITY_DESCRIPTOR MakeRestrictiveDescriptor() {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)", SDDL_REVISION_1, &descriptor, nullptr)) {
        return nullptr;
    }
    return descriptor;
}

SECURITY_ATTRIBUTES SecurityAttributes(PSECURITY_DESCRIPTOR descriptor) {
    SECURITY_ATTRIBUTES attributes = {};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    return attributes;
}

}  // namespace

int wmain() {
    const std::wstring mutexName = EnvValue(L"PINYINIME_SM_MUTEX");
    const std::wstring stopName = EnvValue(L"PINYINIME_SM_STOP");
    const std::wstring readyName = EnvValue(L"PINYINIME_SM_READY");
    if (mutexName.empty() || stopName.empty() || readyName.empty()) return 10;

    const int exitBeforeReady = _wtoi(EnvValue(L"PINYINIME_SM_EXIT_BEFORE_READY").c_str());
    if (exitBeforeReady > 0) return exitBeforeReady;

    const bool denyMutex = EnvValue(L"PINYINIME_SM_DENY_MUTEX") == L"1";
    const bool denyStop = EnvValue(L"PINYINIME_SM_DENY_STOP") == L"1";
    const bool ignoreStop = EnvValue(L"PINYINIME_SM_IGNORE_STOP") == L"1";

    PSECURITY_DESCRIPTOR mutexDescriptor =
        denyMutex ? MakeRestrictiveDescriptor() : nullptr;
    SECURITY_ATTRIBUTES mutexSa = SecurityAttributes(mutexDescriptor);
    SetLastError(ERROR_SUCCESS);
    unique_handle mutex(CreateMutexW(
        denyMutex && mutexDescriptor != nullptr ? &mutexSa : nullptr,
        TRUE, mutexName.c_str()));
    const DWORD mutexCreateError = GetLastError();
    if (mutexDescriptor != nullptr) LocalFree(mutexDescriptor);
    if (!mutex.valid()) {
        // ERROR_ACCESS_DENIED means an existing instance created the mutex
        // with a DACL this process cannot open. That is the stale-instance
        // condition the production installer must detect and stop.
        return mutexCreateError == ERROR_ACCESS_DENIED ? 3 : 2;
    }
    if (mutexCreateError == ERROR_ALREADY_EXISTS) {
        const DWORD wait = WaitForSingleObject(mutex.get(), 0);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return 0;
    }

    PSECURITY_DESCRIPTOR stopDescriptor =
        denyStop ? MakeRestrictiveDescriptor() : nullptr;
    SECURITY_ATTRIBUTES stopSa = SecurityAttributes(stopDescriptor);
    unique_handle stopEvent(CreateEventW(
        denyStop && stopDescriptor != nullptr ? &stopSa : nullptr,
        TRUE, FALSE, stopName.c_str()));
    if (stopDescriptor != nullptr) LocalFree(stopDescriptor);
    if (!stopEvent.valid()) return 4;

    unique_handle readyEvent(CreateEventW(nullptr, TRUE, FALSE, readyName.c_str()));
    if (!readyEvent.valid()) return 5;
    if (!SetEvent(readyEvent.get())) return 6;

    if (ignoreStop) {
        Sleep(60000);
    } else {
        WaitForSingleObject(stopEvent.get(), INFINITE);
    }
    return 0;
}
