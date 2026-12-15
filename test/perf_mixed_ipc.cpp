#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>
#include "../shared/unique_handle.h"
#include "../shared/ipc_protocol.h"
#include "test/test_common.h"

static std::vector<std::pair<std::string,int>> Query(const std::string& payload,
    IpcQueryMode mode, bool mixed, uint32_t scheme,
    unique_handle& queryEvent, unique_handle& replyEvent) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\'); if (slash) *(slash + 1) = 0;
    std::wstring moduleDir(exe);
    unique_handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, TEST_IPC_MAPPING));
    unique_handle query(OpenEventW(EVENT_MODIFY_STATE, FALSE, TEST_IPC_EVT_QUERY));
    unique_handle reply(OpenEventW(SYNCHRONIZE, FALSE, TEST_IPC_EVT_REPLY));
    if (!mapping.valid() || !query.valid() || !reply.valid()) return {};
    void* base = MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!base) return {};
    IpcHeader* hdr = ipcHeader(base);
    char* input = ipcInputBuf(base);
    memcpy(input, payload.c_str(), payload.size() + 1);
    hdr->input_len = static_cast<uint32_t>(payload.size() + 1);
    hdr->output_count = 0; hdr->output_total = 0; hdr->error_code = 0;
    memset(hdr->reserved, 0, sizeof(hdr->reserved));
    hdr->reserved[0] = mode; hdr->reserved[1] = mixed ? IPC_QUERY_FLAG_MIXED_CN_EN : 0;
    hdr->reserved[2] = scheme;
    hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
    MemoryBarrier();
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_QUERY_PENDING);
    SetEvent(query.get());
    std::vector<std::pair<std::string,int>> out;
    if (WaitForSingleObject(reply.get(), IPC_QUERY_TIMEOUT_MS) != WAIT_OBJECT_0) {
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
        UnmapViewOfFile(base); return out;
    }
    IpcCandidate* c = ipcOutputBuf(base);
    for (uint32_t i = 0; i < hdr->output_count; ++i) {
        const char* w = static_cast<const char*>(base) + c[i].word_offset;
        out.emplace_back(w, c[i].frequency);
    }
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&hdr->status), IPC_STATUS_IDLE);
    UnmapViewOfFile(base);
    return out;
}

int main() {
    unique_handle q, r;
    const char* canonical = "uujiasuqi";
    const char* sogou = "uujwsuqi";
    const char* flypy = "uujxsuqi";
    const char* doublePinyin = "uujwsuqi";
    struct Case { const char* raw; uint32_t scheme; };
    Case cases[] = {
        {canonical, IPC_SCHEME_FULL_PINYIN},
        {doublePinyin, 0}, {flypy, 1},
        {"uujwsuqi", 2}, {sogou, 3}, {"uujdsuqi", 4},
        {"uujbsuqi", 5}, {"uujxsuqi", 6}
    };
    int failures = 0;
    for (const auto& tc : cases) {
        auto start = std::chrono::high_resolution_clock::now();
        std::vector<std::pair<std::string,int>> result;
        const int iterations = 100;
        for (int i = 0; i < iterations; ++i) {
            result = Query(std::string(canonical) + '\0' + tc.raw, IPC_QUERY_MODE_LOOKUP,
                           true, tc.scheme, q, r);
        }
        auto end = std::chrono::high_resolution_clock::now();
        const double us = std::chrono::duration<double, std::micro>(end - start).count() / iterations;
        const bool hit = std::any_of(result.begin(), result.end(), [](const auto& e) {
            return e.first == u8"UU加速器";
        });
        std::printf("scheme=%u hit=%s avg=%.1fus\n", tc.scheme, hit ? "yes" : "no", us);
        if (!hit || us > 5000.0) ++failures;
    }
    return failures ? 1 : 0;
}
