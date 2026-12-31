#include "../shared/ipc_fail_open.h"

#include <cstdio>

namespace {

int g_failures = 0;
void Check(bool ok, const char* name) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", name);
        ++g_failures;
    }
}

}  // namespace

int wmain() {
    using pinyin_ipc::ShouldFailOpenTextInput;
    Check(ShouldFailOpenTextInput('A', false, false, true, false, false, false,
                                  false, true, false),
          "lowercase letter fails open when service is unavailable");
    Check(!ShouldFailOpenTextInput('A', true, false, true, false, false, false,
                                   false, true, false),
          "shift+letter stays with host");
    Check(!ShouldFailOpenTextInput('A', false, true, true, false, false, false,
                                   false, true, false),
          "Caps Lock passes through");
    Check(!ShouldFailOpenTextInput('A', false, false, true, true, false, false,
                                   false, true, false),
          "Ctrl shortcut is not swallowed");
    Check(!ShouldFailOpenTextInput('A', false, false, true, false, false, false,
                                   true, true, false),
          "V mode owns its keys even without dictionary service");
    Check(ShouldFailOpenTextInput(VK_OEM_COMMA, false, false, true, false, false,
                                  false, false, true, false),
          "Chinese punctuation fails open when service is unavailable");
    Check(!ShouldFailOpenTextInput(VK_OEM_COMMA, false, false, true, false, false,
                                   false, false, true, true),
          "service ready keeps Chinese punctuation conversion");
    Check(ShouldFailOpenTextInput('1', true, false, true, false, false, false,
                                  false, true, false),
          "Shift+digit punctuation fails open");
    if (g_failures != 0) {
        std::fprintf(stderr, "%d IPC fail-open test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("PASS: IPC fail-open");
    return 0;
}
