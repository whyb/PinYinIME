#pragma once
// shared/service_mutex_security.h - explicit security descriptor for the
// dictionary service single-instance mutex.
//
// The service runs as SYSTEM (boot task), while installers and maintenance
// commands run elevated or as an interactive user. A default mutex DACL is
// tied to the creating token and can make OpenMutexW return ACCESS_DENIED.
// Callers then cannot distinguish an existing service from a missing one.
//
// Grant only SYSTEM and Administrators access. Other tokens receive
// ERROR_ACCESS_DENIED while the object exists; ServiceManager treats that as
// "running" without ever holding a handle that could keep the object alive or
// allow a lower-privileged process to acquire the mutex.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

class ServiceMutexSecurityAttributes {
public:
    ServiceMutexSecurityAttributes() noexcept {
        m_sa.nLength = sizeof(m_sa);
        m_sa.bInheritHandle = FALSE;
        m_sa.lpSecurityDescriptor = nullptr;

        const wchar_t* sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)";
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl, SDDL_REVISION_1, &m_sd, nullptr) &&
            m_sd != nullptr) {
            m_sa.lpSecurityDescriptor = m_sd;
        }
    }

    ~ServiceMutexSecurityAttributes() {
        if (m_sd != nullptr) LocalFree(m_sd);
    }

    ServiceMutexSecurityAttributes(const ServiceMutexSecurityAttributes&) = delete;
    ServiceMutexSecurityAttributes& operator=(
        const ServiceMutexSecurityAttributes&) = delete;

    LPSECURITY_ATTRIBUTES get() noexcept {
        return m_sa.lpSecurityDescriptor != nullptr ? &m_sa : nullptr;
    }

private:
    SECURITY_ATTRIBUTES m_sa = {};
    PSECURITY_DESCRIPTOR m_sd = nullptr;
};
