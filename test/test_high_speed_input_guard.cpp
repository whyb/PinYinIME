// test/test_high_speed_input_guard.cpp — Median/frequency degradation policy tests
#include "../dll/high_speed_input_guard.h"

#include <cstdint>
#include <cstdio>

namespace {

int g_checks = 0;

#define EXPECT(condition)                                                     \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(condition)) {                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
                         #condition);                                         \
            return 1;                                                         \
        }                                                                     \
    } while (0)

int TestDefaults() {
    HighSpeedInputConfig config;
    EXPECT(config.enabled);
    EXPECT(config.lengthThreshold == 8);
    EXPECT(config.windowSize == 5);
    EXPECT(config.inputDecisionCount == 3);
    EXPECT(config.backspaceDecisionCount == 4);
    EXPECT(config.frequencyThresholdMs == 60);
    EXPECT(config.backspaceFrequencyThresholdMs == 60);
    EXPECT(config.inputResumeDelayMs == 100);
    EXPECT(config.backspaceResumeDelayMs == 140);
    return 0;
}

int TestSlowInputNeverDegrades() {
    HighSpeedInputGuard guard;
    for (int i = 0; i < 12; ++i) {
        const auto decision = guard.onEvent(
            static_cast<std::int64_t>(i) * 61,
            HighSpeedInputGuard::EventKind::Input,
            static_cast<std::size_t>(8 + i));
        EXPECT(!decision.degraded);
    }
    EXPECT(!guard.degraded());
    return 0;
}

int TestFastInputDegradesAfterThreeIntervals() {
    HighSpeedInputGuard guard;
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Input, 8).degraded);
    EXPECT(!guard.onEvent(30, HighSpeedInputGuard::EventKind::Input, 9).degraded);
    EXPECT(!guard.onEvent(60, HighSpeedInputGuard::EventKind::Input, 10).degraded);
    const auto decision =
        guard.onEvent(90, HighSpeedInputGuard::EventKind::Input, 11);
    EXPECT(decision.degraded);
    EXPECT(decision.enteredDegradation);
    EXPECT(decision.resumeDelayMs == 100);
    EXPECT(guard.pendingResumeMs(189) == 1);
    EXPECT(!guard.tryResume(189));
    EXPECT(guard.tryResume(190));
    EXPECT(!guard.degraded());
    return 0;
}

int TestBackspaceIsMoreConservative() {
    HighSpeedInputGuard guard;
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Backspace, 12).degraded);
    EXPECT(!guard.onEvent(20, HighSpeedInputGuard::EventKind::Backspace, 11).degraded);
    EXPECT(!guard.onEvent(40, HighSpeedInputGuard::EventKind::Backspace, 10).degraded);
    EXPECT(!guard.onEvent(60, HighSpeedInputGuard::EventKind::Backspace, 9).degraded);
    const auto decision =
        guard.onEvent(80, HighSpeedInputGuard::EventKind::Backspace, 8);
    EXPECT(decision.degraded);
    EXPECT(decision.enteredDegradation);
    EXPECT(decision.resumeDelayMs == 140);
    return 0;
}

int TestLengthFloorAndKindSwitch() {
    HighSpeedInputGuard guard;
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Input, 7).degraded);
    EXPECT(!guard.onEvent(80, HighSpeedInputGuard::EventKind::Input, 8).degraded);
    EXPECT(!guard.onEvent(180, HighSpeedInputGuard::EventKind::Input, 9).degraded);
    EXPECT(!guard.onEvent(300, HighSpeedInputGuard::EventKind::Input, 10).degraded);
    EXPECT(!guard.onEvent(440, HighSpeedInputGuard::EventKind::Input, 11).degraded);
    EXPECT(!guard.degraded());
    const auto below =
        guard.onEvent(610, HighSpeedInputGuard::EventKind::Backspace, 7);
    EXPECT(!below.degraded);
    EXPECT(!guard.degraded());
    return 0;
}

int TestSingleSlowTailIsAPause() {
    HighSpeedInputGuard guard;
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Input, 8).degraded);
    EXPECT(!guard.onEvent(20, HighSpeedInputGuard::EventKind::Input, 9).degraded);
    EXPECT(!guard.onEvent(40, HighSpeedInputGuard::EventKind::Input, 10).degraded);
    EXPECT(!guard.onEvent(180, HighSpeedInputGuard::EventKind::Input, 11).degraded);
    EXPECT(!guard.degraded());
    return 0;
}

int TestFastBurstThenSlowAppendReturnsToFullPath() {
    HighSpeedInputGuard guard;
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Input, 8).degraded);
    EXPECT(!guard.onEvent(20, HighSpeedInputGuard::EventKind::Input, 9).degraded);
    EXPECT(!guard.onEvent(40, HighSpeedInputGuard::EventKind::Input, 10).degraded);
    EXPECT(guard.onEvent(60, HighSpeedInputGuard::EventKind::Input, 11).degraded);
    EXPECT(guard.degraded());
    const auto slow =
        guard.onEvent(160, HighSpeedInputGuard::EventKind::Input, 12);
    EXPECT(!slow.degraded);
    EXPECT(slow.resumeDelayMs == 0);
    EXPECT(!guard.degraded());
    return 0;
}

int TestBackspaceThresholdIsIndependent() {
    HighSpeedInputConfig config;
    config.backspaceFrequencyThresholdMs = 20;
    HighSpeedInputGuard guard(config);
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Backspace, 10).degraded);
    EXPECT(!guard.onEvent(30, HighSpeedInputGuard::EventKind::Backspace, 9).degraded);
    EXPECT(!guard.onEvent(60, HighSpeedInputGuard::EventKind::Backspace, 8).degraded);
    EXPECT(!guard.onEvent(90, HighSpeedInputGuard::EventKind::Backspace, 7).degraded);
    return 0;
}

int TestConfigurableThresholds() {
    HighSpeedInputConfig config;
    config.lengthThreshold = 10;
    config.frequencyThresholdMs = 40;
    config.inputResumeDelayMs = 80;
    HighSpeedInputGuard guard(config);
    EXPECT(!guard.onEvent(0, HighSpeedInputGuard::EventKind::Input, 9).degraded);
    EXPECT(!guard.onEvent(10, HighSpeedInputGuard::EventKind::Input, 11).degraded);
    EXPECT(!guard.onEvent(20, HighSpeedInputGuard::EventKind::Input, 12).degraded);
    const auto decision =
        guard.onEvent(30, HighSpeedInputGuard::EventKind::Input, 13);
    EXPECT(decision.degraded);
    EXPECT(decision.resumeDelayMs == 80);
    return 0;
}

}  // namespace

int main() {
    if (TestDefaults()) return 1;
    if (TestSlowInputNeverDegrades()) return 1;
    if (TestFastInputDegradesAfterThreeIntervals()) return 1;
    if (TestBackspaceIsMoreConservative()) return 1;
    if (TestLengthFloorAndKindSwitch()) return 1;
    if (TestSingleSlowTailIsAPause()) return 1;
    if (TestFastBurstThenSlowAppendReturnsToFullPath()) return 1;
    if (TestBackspaceThresholdIsIndependent()) return 1;
    if (TestConfigurableThresholds()) return 1;
    std::printf("All high-speed input guard tests passed (%d checks)\n", g_checks);
    return 0;
}
