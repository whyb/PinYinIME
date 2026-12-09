// test/test_high_speed_engine.cpp - Engine integration for degradation/resume
#include "../dll/pinyin_engine.h"

#include <cstdio>
#include <string>

HINSTANCE g_hDllInst = nullptr;

namespace {

int Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        return 1;
    }
    return 0;
}

}  // namespace

int main() {
    PinyinSettings settings;
    settings.highSpeedLengthThreshold = 8;
    settings.highSpeedWindowSize = 5;
    settings.highSpeedInputDecisionCount = 3;
    settings.highSpeedBackspaceDecisionCount = 4;
    settings.highSpeedFrequencyThresholdMs = 10000;
    settings.highSpeedBackspaceFrequencyThresholdMs = 10000;
    settings.highSpeedInputResumeDelayMs = 5;
    settings.highSpeedBackspaceResumeDelayMs = 5;

    PinyinEngine engine;
    engine.setSettings(&settings);
    engine.m_userDict["nihaoma"] = {{"你好吗", 100}};
    engine.m_userDict["nihaoman"] = {{"你好满", 100}};

    for (char ch : std::string("nihaoma")) {
        engine.addChar(ch);
    }
    if (Check(!engine.IsHighSpeedDegraded(),
              "fast input is disabled below the configured length floor")) return 1;
    if (Check(engine.m_lookupKey == "nihaoma",
              "full path should derive the current lookup key")) return 1;

    engine.addChar('x');  // 8th char: three 0ms intervals => degrade
    if (Check(engine.IsHighSpeedDegraded(),
              "fast long input should enter degradation")) return 1;
    if (Check(engine.m_lookupKey == "nihaoma",
              "degraded event must not run the heavy dictionary path")) return 1;
    if (Check(engine.displayBuffer() == "ni'hao'ma'x",
              "display projection must update immediately while degraded")) return 1;

    Sleep(20);
    if (Check(engine.ResumeHighSpeedDeferredCandidates(),
              "pause should run one full candidate pass")) return 1;
    if (Check(!engine.IsHighSpeedDegraded(), "pause should leave degradation")) return 1;
    if (Check(engine.m_lookupKey == "nihaomax",
              "resume should derive the current full lookup key")) return 1;

    std::printf("All high-speed engine tests passed\n");
    return 0;
}
