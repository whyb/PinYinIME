#include <cstdio>
#include <string>

#include "opencc_converter.h"

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : "build/opencc_runtime";
    std::wstring wideDirectory(directory.begin(), directory.end());
    OpenCCConverter converter;
    converter.initialize(wideDirectory);

    struct Case {
        ChineseConversion mode;
        const char* input;
        const char* expected;
    };
    const Case cases[] = {
        {ChineseConversion::None, "汉字鼠标", "汉字鼠标"},
        {ChineseConversion::OpenCCStandard, "汉字", "漢字"},
        {ChineseConversion::Taiwan, "汉字", "漢字"},
        {ChineseConversion::HongKong, "汉字", "漢字"},
        {ChineseConversion::TaiwanPhrases, "鼠标", "滑鼠"},
    };
    for (const Case& item : cases) {
        const std::string actual = converter.convertUtf8(item.input, item.mode);
        if (actual != item.expected) {
            std::fprintf(stderr, "FAIL: %s -> %s (expected %s)\n",
                         item.input, actual.c_str(), item.expected);
            return 1;
        }
    }
    std::printf("All OpenCC conversion tests passed\n");
    return 0;
}
