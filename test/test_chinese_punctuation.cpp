#include "../shared/chinese_punctuation.h"
#include <cstdio>
#include <cstring>

static int failures = 0;

static void Expect(DWORD vk, bool shift, const wchar_t* expected) {
    const ChinesePunctuationChoice choice =
        ResolveChinesePunctuation(vk, shift, true, true);
    if (!choice.text || wcscmp(choice.text, expected) != 0) {
        std::printf("FAIL: vk=0x%02X shift=%d\n", static_cast<unsigned>(vk), shift ? 1 : 0);
        ++failures;
    }
}

int main() {
    Expect(VK_OEM_1, false, L"\xFF1B");
    Expect(VK_OEM_1, true,  L"\xFF1A");
    Expect(VK_OEM_2, false, L"\x3001");
    Expect(VK_OEM_2, true,  L"\xFF1F");
    Expect(VK_OEM_3, false, L"\x00B7");
    Expect(VK_OEM_3, true,  L"\xFF5E");
    Expect(VK_OEM_4, false, L"\x3010");
    Expect(VK_OEM_4, true,  L"\xFF5B");
    Expect(VK_OEM_5, false, L"\x3001");
    Expect(VK_OEM_5, true,  L"\xFF5C");
    Expect(VK_OEM_6, false, L"\x3011");
    Expect(VK_OEM_6, true,  L"\xFF5D");
    Expect(VK_OEM_102, false, L"\x3001");
    Expect(VK_OEM_102, true,  L"\xFF5C");
    Expect(VK_OEM_COMMA, false, L"\xFF0C");
    Expect(VK_OEM_COMMA, true,  L"\x300A");
    Expect(VK_OEM_PERIOD, false, L"\x3002");
    Expect(VK_OEM_PERIOD, true,  L"\x300B");
    Expect(VK_OEM_MINUS, false, L"\xFF0D");
    Expect(VK_OEM_MINUS, true,  L"\x2014\x2014");
    Expect(VK_OEM_PLUS, false, L"\xFF1D");
    Expect(VK_OEM_PLUS, true,  L"\xFF0B");
    Expect('0', true, L"\xFF09");
    Expect('1', true, L"\xFF01");
    Expect('2', true, L"\xFF20");
    Expect('3', true, L"\xFF03");
    Expect('4', true, L"\xFFE5");
    Expect('5', true, L"\xFF05");
    Expect('6', true, L"\x2026\x2026");
    Expect('7', true, L"\xFF06");
    Expect('8', true, L"\xFF0A");
    Expect('9', true, L"\xFF08");

    ChinesePunctuationChoice choice =
        ResolveChinesePunctuation(VK_OEM_7, false, true, true);
    if (!choice.text || wcscmp(choice.text, L"\x2018") != 0 || !choice.toggleSingleQuote) {
        std::puts("FAIL: opening single quote");
        ++failures;
    }
    choice = ResolveChinesePunctuation(VK_OEM_7, false, true, false);
    if (!choice.text || wcscmp(choice.text, L"\x2019") != 0 || !choice.toggleSingleQuote) {
        std::puts("FAIL: closing single quote");
        ++failures;
    }
    choice = ResolveChinesePunctuation(VK_OEM_7, true, true, true);
    if (!choice.text || wcscmp(choice.text, L"\x201C") != 0 || !choice.toggleDoubleQuote) {
        std::puts("FAIL: opening double quote");
        ++failures;
    }
    choice = ResolveChinesePunctuation(VK_OEM_7, true, false, true);
    if (!choice.text || wcscmp(choice.text, L"\x201D") != 0 || !choice.toggleDoubleQuote) {
        std::puts("FAIL: closing double quote");
        ++failures;
    }

    if (!ShouldUseChinesePunctuation(true, false, true)) {
        std::puts("FAIL: Chinese mode should use full-width punctuation");
        ++failures;
    }
    if (ShouldUseChinesePunctuation(false, false, true)) {
        std::puts("FAIL: English mode must keep ASCII punctuation");
        ++failures;
    }
    if (ShouldUseChinesePunctuation(true, true, true)) {
        std::puts("FAIL: Caps Lock A mode must keep ASCII punctuation");
        ++failures;
    }
    if (ShouldUseChinesePunctuation(true, false, false)) {
        std::puts("FAIL: disabled setting must keep ASCII punctuation");
        ++failures;
    }

    if (failures == 0) std::puts("Chinese punctuation mapping tests passed");
    return failures == 0 ? 0 : 1;
}
