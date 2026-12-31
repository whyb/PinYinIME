#pragma once
// exe/task_scheduler.h - small Task Scheduler 2.0 helpers shared by the
// installer, uninstaller, service manager and maintenance finalizer.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <taskschd.h>
#include <comdef.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace pinyin_tasks {

inline constexpr wchar_t kServiceTaskName[] = L"PinyinIME Dict Service";
inline constexpr wchar_t kInstallFinalizeTaskName[] = L"PinyinIME Install Finalize";
inline constexpr wchar_t kUserFinalizeTaskName[] = L"PinyinIME User Finalize";

enum class TriggerKind {
    Boot,
    Logon,
};

inline std::wstring FormatHResult(HRESULT hr) {
    wchar_t buffer[32] = {};
    swprintf_s(buffer, L"0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
}

class ComApartment {
public:
    ComApartment() {
        result_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        owns_ = result_ == S_OK;
        usable_ = SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }
    ~ComApartment() {
        if (owns_) CoUninitialize();
    }
    bool usable() const { return usable_; }
    HRESULT result() const { return result_; }
private:
    HRESULT result_ = E_FAIL;
    bool owns_ = false;
    bool usable_ = false;
};

inline HRESULT Connect(ITaskService** service) {
    if (service == nullptr) return E_POINTER;
    *service = nullptr;
    ITaskService* value = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_ITaskService,
                                  reinterpret_cast<void**>(&value));
    if (FAILED(hr)) return hr;
    hr = value->Connect(_variant_t(), _variant_t(), _variant_t(), _variant_t());
    if (FAILED(hr)) {
        value->Release();
        return hr;
    }
    *service = value;
    return S_OK;
}

inline bool IsTaskNotFound(HRESULT hr) {
    return hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
           hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) ||
           hr == E_INVALIDARG;
}

inline bool EnsureSystemTask(const wchar_t* taskName,
                             TriggerKind triggerKind,
                             const std::wstring& executablePath,
                             const std::wstring& arguments,
                             const std::wstring& workingDirectory,
                             std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    if (taskName == nullptr || executablePath.empty() || workingDirectory.empty()) {
        if (error != nullptr) *error = L"计划任务参数无效";
        return false;
    }
    ComApartment com;
    if (!com.usable()) {
        if (error != nullptr) *error = L"无法初始化计划任务 COM: " + FormatHResult(com.result());
        return false;
    }

    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    ITaskDefinition* task = nullptr;
    IPrincipal* principal = nullptr;
    ITriggerCollection* triggers = nullptr;
    ITrigger* trigger = nullptr;
    IBootTrigger* bootTrigger = nullptr;
    ILogonTrigger* logonTrigger = nullptr;
    IActionCollection* actions = nullptr;
    IAction* action = nullptr;
    IExecAction* exec = nullptr;
    ITaskSettings* settings = nullptr;
    IRegisteredTask* registered = nullptr;
    bool ok = false;
    HRESULT hr = Connect(&service);
    if (FAILED(hr)) goto done;
    hr = service->GetFolder(_bstr_t(L"\\"), &root);
    if (FAILED(hr)) goto done;
    hr = service->NewTask(0, &task);
    if (FAILED(hr)) goto done;

    hr = task->get_Principal(&principal);
    if (FAILED(hr)) goto done;
    hr = principal->put_LogonType(TASK_LOGON_SERVICE_ACCOUNT);
    if (FAILED(hr)) goto done;
    hr = principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST);
    if (FAILED(hr)) goto done;
    hr = principal->put_UserId(_bstr_t(L"SYSTEM"));
    if (FAILED(hr)) goto done;

    hr = task->get_Triggers(&triggers);
    if (FAILED(hr)) goto done;
    if (triggerKind == TriggerKind::Boot) {
        hr = triggers->Create(TASK_TRIGGER_BOOT, &trigger);
        if (FAILED(hr)) goto done;
        hr = trigger->QueryInterface(IID_IBootTrigger,
                                     reinterpret_cast<void**>(&bootTrigger));
        if (FAILED(hr)) goto done;
        bootTrigger->put_Id(_bstr_t(L"BootTrigger"));
    } else {
        hr = triggers->Create(TASK_TRIGGER_LOGON, &trigger);
        if (FAILED(hr)) goto done;
        hr = trigger->QueryInterface(IID_ILogonTrigger,
                                     reinterpret_cast<void**>(&logonTrigger));
        if (FAILED(hr)) goto done;
        logonTrigger->put_Id(_bstr_t(L"LogonTrigger"));
    }

    hr = task->get_Actions(&actions);
    if (FAILED(hr)) goto done;
    hr = actions->Create(TASK_ACTION_EXEC, &action);
    if (FAILED(hr)) goto done;
    hr = action->QueryInterface(IID_IExecAction,
                                reinterpret_cast<void**>(&exec));
    if (FAILED(hr)) goto done;
    hr = exec->put_Path(_bstr_t(executablePath.c_str()));
    if (FAILED(hr)) goto done;
    if (!arguments.empty()) {
        hr = exec->put_Arguments(_bstr_t(arguments.c_str()));
        if (FAILED(hr)) goto done;
    }
    hr = exec->put_WorkingDirectory(_bstr_t(workingDirectory.c_str()));
    if (FAILED(hr)) goto done;

    hr = task->get_Settings(&settings);
    if (FAILED(hr)) goto done;
    settings->put_Enabled(VARIANT_TRUE);
    settings->put_Hidden(VARIANT_TRUE);
    settings->put_StartWhenAvailable(VARIANT_TRUE);
    settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
    settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
    settings->put_ExecutionTimeLimit(_bstr_t(L"PT30M"));
    settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);

    hr = root->RegisterTaskDefinition(
        _bstr_t(taskName), task, TASK_CREATE_OR_UPDATE,
        _variant_t(L"SYSTEM"), _variant_t(), TASK_LOGON_SERVICE_ACCOUNT,
        _variant_t(L""), &registered);
    if (SUCCEEDED(hr)) ok = true;

done:
    if (error != nullptr && !ok) {
        *error = L"注册计划任务失败: " + FormatHResult(hr);
    }
    if (registered != nullptr) registered->Release();
    if (settings != nullptr) settings->Release();
    if (exec != nullptr) exec->Release();
    if (action != nullptr) action->Release();
    if (actions != nullptr) actions->Release();
    if (logonTrigger != nullptr) logonTrigger->Release();
    if (bootTrigger != nullptr) bootTrigger->Release();
    if (trigger != nullptr) trigger->Release();
    if (triggers != nullptr) triggers->Release();
    if (principal != nullptr) principal->Release();
    if (task != nullptr) task->Release();
    if (root != nullptr) root->Release();
    if (service != nullptr) service->Release();
    return ok;
}

inline bool SetTaskEnabled(const wchar_t* taskName, bool enabled,
                           std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    ComApartment com;
    if (!com.usable()) {
        if (error != nullptr) *error = L"无法初始化计划任务 COM";
        return false;
    }
    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    IRegisteredTask* task = nullptr;
    bool ok = false;
    HRESULT hr = Connect(&service);
    if (FAILED(hr)) goto done;
    hr = service->GetFolder(_bstr_t(L"\\"), &root);
    if (FAILED(hr)) goto done;
    hr = root->GetTask(_bstr_t(taskName), &task);
    if (FAILED(hr)) goto done;
    hr = task->put_Enabled(enabled ? VARIANT_TRUE : VARIANT_FALSE);
    if (SUCCEEDED(hr)) ok = true;

done:
    if (!ok && error != nullptr) {
        *error = L"更新计划任务状态失败: " + FormatHResult(hr);
    }
    if (task != nullptr) task->Release();
    if (root != nullptr) root->Release();
    if (service != nullptr) service->Release();
    return ok;
}

inline bool DeleteTask(const wchar_t* taskName,
                       std::wstring* error = nullptr) {
    if (error != nullptr) error->clear();
    ComApartment com;
    if (!com.usable()) {
        if (error != nullptr) *error = L"无法初始化计划任务 COM";
        return false;
    }
    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    bool ok = false;
    HRESULT hr = Connect(&service);
    if (FAILED(hr)) goto done;
    hr = service->GetFolder(_bstr_t(L"\\"), &root);
    if (FAILED(hr)) goto done;
    hr = root->DeleteTask(_bstr_t(taskName), 0);
    if (SUCCEEDED(hr) || IsTaskNotFound(hr)) ok = true;

done:
    if (!ok && error != nullptr) {
        *error = L"删除计划任务失败: " + FormatHResult(hr);
    }
    if (root != nullptr) root->Release();
    if (service != nullptr) service->Release();
    return ok;
}

inline bool TaskExists(const wchar_t* taskName,
                       bool* exists,
                       std::wstring* error = nullptr) {
    if (exists == nullptr) return false;
    *exists = false;
    if (error != nullptr) error->clear();
    ComApartment com;
    if (!com.usable()) {
        if (error != nullptr) *error = L"无法初始化计划任务 COM";
        return false;
    }
    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    IRegisteredTask* task = nullptr;
    bool ok = false;
    HRESULT hr = Connect(&service);
    if (FAILED(hr)) goto done;
    hr = service->GetFolder(_bstr_t(L"\\"), &root);
    if (FAILED(hr)) goto done;
    hr = root->GetTask(_bstr_t(taskName), &task);
    if (SUCCEEDED(hr)) {
        *exists = true;
        ok = true;
    } else if (IsTaskNotFound(hr)) {
        ok = true;
    }

done:
    if (!ok && error != nullptr) {
        *error = L"查询计划任务失败: " + FormatHResult(hr);
    }
    if (task != nullptr) task->Release();
    if (root != nullptr) root->Release();
    if (service != nullptr) service->Release();
    return ok;
}

}  // namespace pinyin_tasks
