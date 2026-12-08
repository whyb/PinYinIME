// test/test_dict_client_nonblocking.cpp — Activation must not wait for service
#include <windows.h>

#include <cstdio>

#include "../dll/dict_client.h"

int main() {
    DictClient client;
    const ULONGLONG start = GetTickCount64();
    client.init();
    const ULONGLONG elapsed = GetTickCount64() - start;
    client.shutdown();

    std::printf("DictClient::init elapsed=%llu ms connected=%s\n",
                static_cast<unsigned long long>(elapsed),
                client.isReady() ? "yes" : "no");
    if (elapsed >= 1000) {
        std::fprintf(stderr, "FAIL: DictClient::init blocked activation thread\n");
        return 1;
    }
    std::printf("DictClient non-blocking init test passed\n");
    return 0;
}

