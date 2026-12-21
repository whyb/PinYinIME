// test/test_service_log.cpp — bounded asynchronous service logger tests.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../service/service_log.h"
#include "../shared/runtime_paths.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) ++g_failures;
}

uint64_t FileSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return UINT64_MAX;
    }
    return (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

bool ReadAll(const std::wstring& path, std::string* out) {
    out->clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        size.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    size_t total = 0;
    while (total < out->size()) {
        DWORD read = 0;
        const DWORD request = static_cast<DWORD>(
            (std::min)(out->size() - total, static_cast<size_t>(64u * 1024u)));
        if (!ReadFile(file, out->data() + total, request, &read, nullptr) || read == 0) {
            CloseHandle(file);
            return false;
        }
        total += read;
    }
    CloseHandle(file);
    return true;
}

void RemoveTree(const std::wstring& path) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 ||
                wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring child = path + L"\\" + data.cFileName;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveTree(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(path.c_str());
}

bool WriteFileBytes(const std::wstring& path, const std::string& data) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = data.empty() ||
        (WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
         written == data.size());
    CloseHandle(file);
    return ok;
}

size_t CountBackups(const std::wstring& base, size_t maxBackups) {
    size_t count = 0;
    for (size_t i = 1; i <= maxBackups; ++i) {
        if (FileSize(base + L"." + std::to_wstring(i)) != UINT64_MAX) ++count;
    }
    return count;
}

uint64_t TotalLogBytes(const std::wstring& base, size_t maxBackups) {
    uint64_t total = 0;
    uint64_t size = FileSize(base);
    if (size != UINT64_MAX) total += size;
    for (size_t i = 1; i <= maxBackups; ++i) {
        size = FileSize(base + L"." + std::to_wstring(i));
        if (size != UINT64_MAX) total += size;
    }
    return total;
}

bool AllLogSizesBounded(const std::wstring& base, size_t maxBackups,
                        uint64_t maxFileBytes) {
    uint64_t size = FileSize(base);
    if (size != UINT64_MAX && size > maxFileBytes) return false;
    for (size_t i = 1; i <= maxBackups; ++i) {
        size = FileSize(base + L"." + std::to_wstring(i));
        if (size != UINT64_MAX && size > maxFileBytes) return false;
    }
    return true;
}

double Percentile(std::vector<int64_t> values, double percent) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double position =
        percent * static_cast<double>(values.size() - 1) / 100.0;
    const size_t low = static_cast<size_t>(position);
    const size_t high = (std::min)(low + 1, values.size() - 1);
    const double fraction = position - static_cast<double>(low);
    return static_cast<double>(values[low]) * (1.0 - fraction) +
           static_cast<double>(values[high]) * fraction;
}

int RunCrashChild(const std::wstring& logPath) {
    pinyin_service::ServiceLogger logger;
    pinyin_service::ServiceLogger::Options options;
    options.max_file_bytes = 1024;
    options.max_backups = 2;
    options.max_message_bytes = 256;
    logger.Initialize(logPath, options);
    for (int i = 0; i < 40; ++i) {
        logger.Enqueue("child-line-" + std::to_string(i) + "-" +
                       std::string(180, 'x'));
    }
    logger.Flush();
    for (int i = 0; i < 200; ++i) {
        logger.Enqueue("crash-tail-" + std::to_string(i) + "-" +
                       std::string(180, 'y'));
    }
    TerminateProcess(GetCurrentProcess(), 137);
    return 137;
}

int RunTests() {
    wchar_t tempBuffer[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tempBuffer) == 0) return 1;
    const std::wstring root = std::wstring(tempBuffer) +
        L"pinyinime_service_log_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64());
    pinyin_paths::EnsureDirectoryW(root);

    const std::wstring logPath = root + L"\\logs\\service.log";
    {
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 1024;
        options.max_backups = 2;
        options.max_message_bytes = 256;
        options.normal_queue_capacity = 128;
        options.critical_queue_capacity = 32;
        Check(logger.Initialize(logPath, options),
              "logger initializes in isolated temp directory");
        for (int i = 0; i < 48; ++i) {
            logger.Enqueue("line-" + std::to_string(i) + "-" +
                           std::string(180, 'a'));
        }
        logger.Flush();
        Check(logger.rotations() >= 3,
              "high-volume logging performs multiple rotations");
        Check(CountBackups(logPath, 2) <= 2,
              "old backups beyond retention limit are removed");
        Check(AllLogSizesBounded(logPath, 2, 1024),
              "every retained log file respects size cap");
        Check(TotalLogBytes(logPath, 2) <= 3 * 1024,
              "total log directory size stays within cap");
        std::printf("LOG_ROTATION\trotations=%llu\tbackups=%zu\ttotal_bytes=%llu\tcurrent_file_bytes=%llu\n",
                    static_cast<unsigned long long>(logger.rotations()),
                    CountBackups(logPath, 2),
                    static_cast<unsigned long long>(TotalLogBytes(logPath, 2)),
                    static_cast<unsigned long long>(FileSize(logPath)));
        std::string current;
        Check(ReadAll(logPath, &current) &&
                  current.find("line-47-") != std::string::npos,
              "current log contains the latest flushed message");
        logger.Shutdown();
        Check(FileSize(logPath) != UINT64_MAX && FileSize(logPath) <= 1024,
              "normal shutdown leaves a bounded log file");
    }

    {
        const std::wstring legacyDir = root + L"\\legacy";
        pinyin_paths::EnsureDirectoryW(legacyDir);
        const std::wstring legacyPath = legacyDir + L"\\service.log";
        {
            HANDLE file = CreateFileW(legacyPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            std::string oversized(10000, 'z');
            DWORD written = 0;
            if (file != INVALID_HANDLE_VALUE) {
                WriteFile(file, oversized.data(), static_cast<DWORD>(oversized.size()),
                          &written, nullptr);
                CloseHandle(file);
            }
        }
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 1024;
        options.max_backups = 2;
        logger.Initialize(legacyPath, options);
        logger.Enqueue("new-line");
        logger.Shutdown();
        Check(AllLogSizesBounded(legacyPath, 2, 1024) &&
                  TotalLogBytes(legacyPath, 2) <= 3 * 1024,
              "pre-existing oversized log is normalized into the bounded set");
        std::printf("LOG_OVERSIZED_NORMALIZE\ttotal_bytes=%llu\tbackups=%zu\n",
                    static_cast<unsigned long long>(TotalLogBytes(legacyPath, 2)),
                    CountBackups(legacyPath, 2));
    }

    {
        const std::wstring blockedPath = root + L"\\blocked.log";
        CreateDirectoryW(blockedPath.c_str(), nullptr);
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 512;
        options.max_backups = 1;
        options.normal_queue_capacity = 16;
        const ULONGLONG start = GetTickCount64();
        logger.Initialize(blockedPath, options);
        for (int i = 0; i < 500; ++i) {
            logger.Enqueue("blocked-" + std::to_string(i));
        }
        logger.Flush();
        logger.Shutdown();
        const ULONGLONG elapsed = GetTickCount64() - start;
        Check(elapsed < 2000 && logger.ioFailed(),
              "disk write failure is isolated and bounded");
    }

    {
        const std::wstring dir = root + L"\\occupied-oversized";
        pinyin_paths::EnsureDirectoryW(dir);
        const std::wstring path = dir + L"\\service.log";
        WriteFileBytes(path, std::string(4096, 'x'));
        HANDLE holder = CreateFileW(
            path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 256;
        options.max_backups = 2;
        options.max_message_bytes = 256;
        const bool init = logger.Initialize(path, options);
        const bool initialized = logger.initialized();
        const uint64_t before = FileSize(path);
        logger.Enqueue("occupied-oversized-line");
        logger.Flush();
        const bool ioFailed = logger.ioFailed();
        const uint64_t after = FileSize(path);
        logger.Shutdown();
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
        Check(!init && !initialized && ioFailed && before == after && after == 4096,
              "occupied oversized current log fails closed without growth");
        std::printf("OCCUPIED_OVERSIZED\tinit=%d\tinitialized=%d\tio_failed=%d\tsize=%llu\n",
                    init ? 1 : 0, initialized ? 1 : 0, ioFailed ? 1 : 0,
                    static_cast<unsigned long long>(after));
    }

    {
        const std::wstring dir = root + L"\\occupied-backup";
        pinyin_paths::EnsureDirectoryW(dir);
        const std::wstring path = dir + L"\\service.log";
        const std::wstring backup = path + L".1";
        WriteFileBytes(path, std::string(16, 'c'));
        WriteFileBytes(backup, std::string(4096, 'b'));
        HANDLE holder = CreateFileW(
            backup.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 256;
        options.max_backups = 2;
        options.max_message_bytes = 256;
        const bool init = logger.Initialize(path, options);
        const uint64_t before = FileSize(backup);
        logger.Enqueue("occupied-backup-line");
        logger.Flush();
        const bool ioFailed = logger.ioFailed();
        const uint64_t after = FileSize(backup);
        logger.Shutdown();
        if (holder != INVALID_HANDLE_VALUE) CloseHandle(holder);
        Check(!init && ioFailed && before == after && after == 4096,
              "occupied oversized backup fails closed without rotation");
    }

    {
        const std::wstring blocker = root + L"\\init-blocker";
        WriteFileBytes(blocker, std::string(16, 'z'));
        const std::wstring badPath = blocker + L"\\logs\\service.log";
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 4096;
        const bool badInit = logger.Initialize(badPath, options);
        const bool badState = logger.initialized();
        const bool badIo = logger.ioFailed();
        logger.Shutdown();
        logger.Shutdown();
        const std::wstring goodPath = root + L"\\retry\\logs\\service.log";
        const bool goodInit = logger.Initialize(goodPath, options);
        const bool goodState = logger.initialized();
        const bool goodIo = logger.ioFailed();
        logger.Enqueue("retry-line");
        logger.Flush();
        std::string retryText;
        const bool readOk = ReadAll(goodPath, &retryText);
        logger.Shutdown();
        Check(!badInit && !badState && badIo && goodInit && goodState && !goodIo &&
                  readOk && retryText.find("retry-line") != std::string::npos,
              "failed initialization is uninitialized and supports direct retry");
        std::printf("INIT_RETRY\tinit_return=%d\tinitialized=%d\tio_failed=%d\tretry_ok=%d\n",
                    badInit ? 1 : 0, badState ? 1 : 0, badIo ? 1 : 0,
                    (goodInit && goodState) ? 1 : 0);
    }

    {
        const std::wstring dir = root + L"\\single-over-remaining";
        pinyin_paths::EnsureDirectoryW(dir);
        const std::wstring path = dir + L"\\service.log";
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 512;
        options.max_backups = 2;
        options.max_message_bytes = 512;
        const bool init = logger.Initialize(path, options);
        logger.Enqueue(std::string(200, 'a'));
        logger.Enqueue(std::string(500, 'b'));
        logger.Flush();
        const uint64_t total = TotalLogBytes(path, 2);
        const bool bounded = AllLogSizesBounded(path, 2, 512) && total <= 3 * 512;
        logger.Shutdown();
        Check(init && bounded, "single line larger than remaining capacity rotates within cap");
    }

    {
        const std::wstring dir = root + L"\\six-mib";
        pinyin_paths::EnsureDirectoryW(dir);
        const std::wstring path = dir + L"\\service.log";
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;  // production limits: 2 MiB x 3
        const bool init = logger.Initialize(path, options);
        const std::string payload(4095, 'm');
        for (int batch = 0; batch < 4; ++batch) {
            for (int i = 0; i < 600; ++i) logger.Enqueue(payload);
            logger.Flush();
        }
        const uint64_t total = TotalLogBytes(path, 2);
        const bool bounded = AllLogSizesBounded(path, 2, 2 * 1024 * 1024) &&
            total <= pinyin_service::kServiceLogMaxTotalBytes;
        logger.Shutdown();
        Check(init && bounded && total <= 6 * 1024 * 1024,
              "repeated production rotations stay within 6 MiB total cap");
    }

    {
        pinyin_service::ServiceLogger logger;
        pinyin_service::ServiceLogger::Options options;
        options.max_file_bytes = 256 * 1024;
        options.max_backups = 2;
        options.max_message_bytes = 256;
        options.normal_queue_capacity = 512;
        options.critical_queue_capacity = 64;
        const std::wstring perfPath = root + L"\\perf\\service.log";
        Check(logger.Initialize(perfPath, options),
              "high-frequency logger initializes");
        std::vector<int64_t> samples;
        samples.reserve(10000);
        for (int i = 0; i < 10000; ++i) {
            const auto start = std::chrono::steady_clock::now();
            logger.Enqueue("perf-" + std::to_string(i) + "-" +
                           std::string(120, 'p'));
            const auto end = std::chrono::steady_clock::now();
            samples.push_back(std::chrono::duration_cast<std::chrono::microseconds>(
                end - start).count());
        }
        logger.Flush();
        const uint64_t dropped = logger.droppedMessages();
        const uint64_t rotations = logger.rotations();
        const uint64_t totalBytes = TotalLogBytes(perfPath, 2);
        logger.Shutdown();
        std::printf("LOG_ENQUEUE_PERF\tp50_us=%.1f\tp95_us=%.1f\tp99_us=%.1f\tmax_us=%lld\tdropped=%llu\trotations=%llu\ttotal_bytes=%llu\n",
                    Percentile(samples, 50), Percentile(samples, 95),
                    Percentile(samples, 99),
                    static_cast<long long>(*std::max_element(
                        samples.begin(), samples.end())),
                    static_cast<unsigned long long>(dropped),
                    static_cast<unsigned long long>(rotations),
                    static_cast<unsigned long long>(totalBytes));
        Check(TotalLogBytes(perfPath, 2) <= 3 * 256 * 1024,
              "high-frequency log directory remains within total cap");
    }

    {
        int sampled = 0;
        for (uint64_t id = 1; id <= 10000; ++id) {
            if (pinyin_service::ShouldEmitQueryLog(id, false, false)) ++sampled;
        }
        Check(sampled == 13,
              "normal query log sampling is bounded (13 of 10000)");
        Check(pinyin_service::ShouldEmitQueryLog(4, true, false) &&
                  pinyin_service::ShouldEmitQueryLog(4, false, true),
              "notable queries and verbose mode bypass normal sampling");
    }

    {
        const std::wstring crashLogPath = root + L"\\crash\\service.log";
        wchar_t exe[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::wstring command = L"\"" + std::wstring(exe, length) +
            L"\" --crash-child \"" + crashLogPath + L"\"";
        std::vector<wchar_t> mutableCommand(command.begin(), command.end());
        mutableCommand.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = {};
        const BOOL created = CreateProcessW(
            nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        DWORD exitCode = 0;
        if (created) {
            WaitForSingleObject(pi.hProcess, 15000);
            GetExitCodeProcess(pi.hProcess, &exitCode);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        Check(created && exitCode == 137,
              "abnormal child process exits without normal logger shutdown");
        Check(AllLogSizesBounded(crashLogPath, 2, 1024) &&
                  CountBackups(crashLogPath, 2) <= 2 &&
                  TotalLogBytes(crashLogPath, 2) <= 3 * 1024,
              "abnormal process exit leaves bounded rotated log files");
    }

    RemoveTree(root);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d service logger test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All service logger tests passed\n");
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 3 && wcscmp(argv[1], L"--crash-child") == 0) {
        return RunCrashChild(argv[2]);
    }
    return RunTests();
}
