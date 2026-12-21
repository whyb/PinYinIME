// service/service_log.h — bounded, asynchronous service logger with rotation.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "../shared/runtime_paths.h"

namespace pinyin_service {

inline constexpr size_t kServiceLogMaxFileBytes = 2u * 1024u * 1024u;
inline constexpr size_t kServiceLogMaxBackups = 2;
inline constexpr size_t kServiceLogMaxMessageBytes = 4096;
inline constexpr size_t kServiceLogCriticalQueueCapacity = 128;
inline constexpr size_t kServiceLogNormalQueueCapacity = 512;
inline constexpr size_t kServiceLogMaxTotalBytes =
    kServiceLogMaxFileBytes * (kServiceLogMaxBackups + 1);
// Normal successful queries are sampled; first requests and periodics are
// retained for diagnostics. Errors can force a log regardless of sampling.
inline bool ShouldEmitQueryLog(uint64_t queryId, bool notable, bool verbose) {
    return verbose || notable || queryId <= 3 || queryId % 1000 == 0;
}

class ServiceLogger {
public:
    struct Options {
        size_t max_file_bytes = kServiceLogMaxFileBytes;
        size_t max_backups = kServiceLogMaxBackups;
        size_t max_message_bytes = kServiceLogMaxMessageBytes;
        size_t normal_queue_capacity = kServiceLogNormalQueueCapacity;
        size_t critical_queue_capacity = kServiceLogCriticalQueueCapacity;
    };

    ServiceLogger() = default;
    ~ServiceLogger() { Shutdown(); }
    ServiceLogger(const ServiceLogger&) = delete;
    ServiceLogger& operator=(const ServiceLogger&) = delete;

    // Lifecycle contract:
    // - Calling Initialize() while Running is an idempotent success.
    // - A failed Initialize() leaves initialized()==false and no worker thread.
    // - After a failed Initialize(), a corrected path may be retried directly.
    // - Shutdown() is idempotent and joins any running worker.
    bool Initialize(const std::wstring& path, Options options = {}) {
        if (path.empty()) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_running.load()) return true;
        if (m_worker.joinable()) {
            // A caller must Shutdown a previously running logger before
            // reconfiguring it. Never leave two workers writing one path.
            m_ioFailed.store(true);
            return false;
        }
        m_path = path;
        m_options = options;
        m_options.max_file_bytes =
            (std::max)(static_cast<size_t>(256), m_options.max_file_bytes);
        m_options.max_backups = (std::min)(m_options.max_backups,
                                           static_cast<size_t>(16));
        m_options.max_message_bytes =
            (std::max)(static_cast<size_t>(128), m_options.max_message_bytes);
        m_options.max_message_bytes =
            (std::min)(m_options.max_message_bytes, m_options.max_file_bytes);
        m_options.normal_queue_capacity =
            (std::max)(static_cast<size_t>(8), m_options.normal_queue_capacity);
        m_options.critical_queue_capacity =
            (std::max)(static_cast<size_t>(8), m_options.critical_queue_capacity);
        m_dropped.store(0);
        m_rotations.store(0);
        m_ioFailed.store(false);
        m_existingPruned = false;
        m_shutdown = false;
        m_workerBusy = false;
        m_criticalQueue.clear();
        m_normalQueue.clear();
        CloseFile();

        const std::wstring directory = ParentDirectory(m_path);
        if (!directory.empty() && !pinyin_paths::EnsureDirectoryW(directory)) {
            m_ioFailed.store(true);
            m_running.store(false);
            return false;
        }
        if (!OpenFile()) {
            CloseFile();
            m_running.store(false);
            return false;
        }
        m_running.store(true);
        try {
            m_worker = std::thread([this] { WorkerLoop(); });
        } catch (...) {
            m_running.store(false);
            CloseFile();
            m_ioFailed.store(true);
            return false;
        }
        return true;
    }

    void Enqueue(std::string line, bool critical = false) noexcept {
        try {
            if (line.empty()) return;
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_running || m_shutdown) {
                m_dropped.fetch_add(1);
                return;
            }
            const size_t cap = m_options.max_message_bytes;
            if (cap > 0 && line.size() > cap) {
                line.resize(cap);
                if (!line.empty()) line.back() = '\n';
            }
            if (critical) {
                if (m_criticalQueue.size() >= m_options.critical_queue_capacity) {
                    // Critical messages are rare. Keep the newest critical
                    // message rather than allowing a wedged disk to grow memory.
                    m_criticalQueue.pop_front();
                    m_dropped.fetch_add(1);
                }
                m_criticalQueue.push_back(std::move(line));
            } else {
                if (m_normalQueue.size() >= m_options.normal_queue_capacity) {
                    // Query/info messages are lossy under pressure. The hot
                    // path never blocks on a full log queue.
                    m_dropped.fetch_add(1);
                    return;
                }
                m_normalQueue.push_back(std::move(line));
            }
            m_cv.notify_one();
        } catch (...) {
            m_dropped.fetch_add(1);
        }
    }

    void Flush() noexcept {
        try {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_flushCv.wait(lock, [this] {
                return !m_running ||
                       (!m_workerBusy && m_criticalQueue.empty() &&
                        m_normalQueue.empty());
            });
        } catch (...) {
        }
    }

    void Shutdown() noexcept {
        try {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_running && !m_worker.joinable()) return;
                m_shutdown = true;
            }
            m_cv.notify_all();
            if (m_worker.joinable()) m_worker.join();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_running = false;
            m_shutdown = false;
            m_workerBusy = false;
            m_criticalQueue.clear();
            m_normalQueue.clear();
            m_flushCv.notify_all();
        } catch (...) {
        }
    }

    bool initialized() const noexcept { return m_running.load(); }
    bool ioFailed() const noexcept { return m_ioFailed.load(); }
    uint64_t droppedMessages() const noexcept { return m_dropped.load(); }
    uint64_t rotations() const noexcept { return m_rotations.load(); }
    size_t maxFileBytes() const noexcept { return m_options.max_file_bytes; }
    size_t maxBackups() const noexcept { return m_options.max_backups; }
    size_t maxTotalBytes() const noexcept {
        return m_options.max_file_bytes * (m_options.max_backups + 1);
    }

private:
    static std::wstring ParentDirectory(const std::wstring& path) {
        const size_t slash = path.find_last_of(L"\\/");
        if (slash == std::wstring::npos || slash == 0) return {};
        return path.substr(0, slash);
    }

    static std::wstring BackupPath(const std::wstring& path, size_t index) {
        return path + L"." + std::to_wstring(index);
    }

    uint64_t InspectSize(const std::wstring& path) const {
        WIN32_FILE_ATTRIBUTE_DATA data = {};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
            return UINT64_MAX;
        }
        return (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    }

    bool PruneOversizedExistingFiles() {
        if (m_existingPruned) return true;
        m_existingPruned = true;
        auto prune = [&](const std::wstring& path) -> bool {
            const uint64_t size = InspectSize(path);
            if (size == UINT64_MAX || size <= m_options.max_file_bytes) return true;
            SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileW(path.c_str())) {
                const uint64_t remaining = InspectSize(path);
                if (remaining != UINT64_MAX &&
                    remaining > m_options.max_file_bytes) {
                    m_ioFailed.store(true);
                    return false;
                }
            }
            return true;
        };
        if (!prune(m_path)) return false;
        for (size_t i = 1; i <= m_options.max_backups; ++i) {
            if (!prune(BackupPath(m_path, i))) return false;
        }
        return true;
    }

    bool OpenFile() {
        if (m_file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size = {};
            if (!GetFileSizeEx(m_file, &size) || size.QuadPart < 0 ||
                static_cast<uint64_t>(size.QuadPart) > m_options.max_file_bytes) {
                m_ioFailed.store(true);
                CloseFile();
                return false;
            }
            m_currentSize = static_cast<uint64_t>(size.QuadPart);
            return true;
        }
        if (m_ioFailed.load()) return false;
        if (!PruneOversizedExistingFiles()) return false;
        HANDLE file = CreateFileW(
            m_path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            m_ioFailed.store(true);
            return false;
        }
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
            static_cast<uint64_t>(size.QuadPart) > m_options.max_file_bytes) {
            CloseHandle(file);
            m_ioFailed.store(true);
            return false;
        }
        m_file = file;
        m_currentSize = static_cast<uint64_t>(size.QuadPart);
        return true;
    }

    void CloseFile() {
        if (m_file != INVALID_HANDLE_VALUE) {
            CloseHandle(m_file);
            m_file = INVALID_HANDLE_VALUE;
        }
        m_currentSize = 0;
    }

    bool Rotate() {
        const uint64_t closedSize = m_currentSize;
        CloseFile();
        const size_t maxBackups = m_options.max_backups;
        if (maxBackups == 0) {
            HANDLE file = CreateFileW(
                m_path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                m_ioFailed.store(true);
                return false;
            }
            CloseHandle(file);
            m_rotations.fetch_add(1);
            return OpenFile();
        }

        // Never keep an oversized pre-existing/current log as a backup; the
        // total retained size must stay within (max_backups + 1) * max_file_bytes.
        for (size_t i = 1; i <= maxBackups; ++i) {
            const std::wstring backup = BackupPath(m_path, i);
            const uint64_t size = InspectSize(backup);
            if (size != UINT64_MAX && size > m_options.max_file_bytes) {
                SetFileAttributesW(backup.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(backup.c_str())) {
                    const uint64_t remaining = InspectSize(backup);
                    if (remaining != UINT64_MAX &&
                        remaining > m_options.max_file_bytes) {
                        m_ioFailed.store(true);
                        return false;
                    }
                }
            }
        }
        for (size_t i = maxBackups; i >= 2; --i) {
            const std::wstring sourcePath = BackupPath(m_path, i - 1);
            const std::wstring targetPath = BackupPath(m_path, i);
            if (!MoveFileExW(sourcePath.c_str(), targetPath.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                    m_ioFailed.store(true);
                    return false;
                }
            }
        }
        const std::wstring firstBackup = BackupPath(m_path, 1);
        if (closedSize > m_options.max_file_bytes) {
            SetFileAttributesW(m_path.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileW(m_path.c_str())) {
                const uint64_t remaining = InspectSize(m_path);
                if (remaining != UINT64_MAX &&
                    remaining > m_options.max_file_bytes) {
                    m_ioFailed.store(true);
                    return false;
                }
            }
        } else {
            if (!MoveFileExW(m_path.c_str(), firstBackup.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                    m_ioFailed.store(true);
                    return false;
                }
            }
        }
        if (!OpenFile()) return false;
        m_rotations.fetch_add(1);
        return true;
    }

    bool WriteAll(const std::string& line) {
        size_t offset = 0;
        while (offset < line.size()) {
            DWORD written = 0;
            const DWORD request = static_cast<DWORD>(
                (std::min)(line.size() - offset, static_cast<size_t>(1u << 20)));
            if (!WriteFile(m_file, line.data() + offset, request, &written, nullptr) ||
                written == 0) {
                m_ioFailed.store(true);
                return false;
            }
            offset += written;
        }
        return true;
    }

    void WriteLine(std::string line) {
        if (m_ioFailed.load() || line.empty()) return;
        if (line.back() != '\n') line.push_back('\n');
        if (line.size() > m_options.max_message_bytes) {
            line.resize(m_options.max_message_bytes);
            if (!line.empty()) line.back() = '\n';
        }
        if (line.size() > m_options.max_file_bytes) {
            line.resize(m_options.max_file_bytes);
            if (!line.empty()) line.back() = '\n';
        }
        if (!OpenFile()) return;
        LARGE_INTEGER actual = {};
        if (!GetFileSizeEx(m_file, &actual) || actual.QuadPart < 0 ||
            static_cast<uint64_t>(actual.QuadPart) > m_options.max_file_bytes) {
            m_ioFailed.store(true);
            CloseFile();
            return;
        }
        m_currentSize = static_cast<uint64_t>(actual.QuadPart);
        if (m_currentSize > m_options.max_file_bytes) {
            m_ioFailed.store(true);
            CloseFile();
            return;
        }
        if (m_currentSize > 0 &&
            line.size() > m_options.max_file_bytes - m_currentSize) {
            if (!Rotate()) return;
            if (!GetFileSizeEx(m_file, &actual) || actual.QuadPart < 0 ||
                static_cast<uint64_t>(actual.QuadPart) > m_options.max_file_bytes) {
                m_ioFailed.store(true);
                CloseFile();
                return;
            }
            m_currentSize = static_cast<uint64_t>(actual.QuadPart);
        }
        if (m_currentSize > m_options.max_file_bytes ||
            line.size() > m_options.max_file_bytes - m_currentSize) {
            m_ioFailed.store(true);
            CloseFile();
            return;
        }
        if (!WriteAll(line)) {
            CloseFile();
            return;
        }
        if (!GetFileSizeEx(m_file, &actual) || actual.QuadPart < 0 ||
            static_cast<uint64_t>(actual.QuadPart) > m_options.max_file_bytes) {
            m_ioFailed.store(true);
            CloseFile();
            return;
        }
        m_currentSize = static_cast<uint64_t>(actual.QuadPart);
    }

    void WorkerLoop() {
        for (;;) {
            std::string message;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [this] {
                    return m_shutdown || !m_criticalQueue.empty() ||
                           !m_normalQueue.empty();
                });
                if (m_criticalQueue.empty() && m_normalQueue.empty()) {
                    if (m_shutdown) {
                        m_workerBusy = false;
                        m_flushCv.notify_all();
                        break;
                    }
                    continue;
                }
                if (!m_criticalQueue.empty()) {
                    message = std::move(m_criticalQueue.front());
                    m_criticalQueue.pop_front();
                } else {
                    message = std::move(m_normalQueue.front());
                    m_normalQueue.pop_front();
                }
                m_workerBusy = true;
            }
            WriteLine(std::move(message));
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_workerBusy = false;
                if (m_criticalQueue.empty() && m_normalQueue.empty()) {
                    m_flushCv.notify_all();
                }
            }
        }
        CloseFile();
    }

    std::wstring m_path;
    Options m_options;
    HANDLE m_file = INVALID_HANDLE_VALUE;
    uint64_t m_currentSize = 0;
    bool m_existingPruned = false;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::condition_variable m_flushCv;
    std::deque<std::string> m_criticalQueue;
    std::deque<std::string> m_normalQueue;
    bool m_shutdown = false;
    bool m_workerBusy = false;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_ioFailed{false};
    std::atomic<uint64_t> m_dropped{0};
    std::atomic<uint64_t> m_rotations{0};
    std::thread m_worker;
};

}  // namespace pinyin_service
