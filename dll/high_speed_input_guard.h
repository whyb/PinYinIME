// dll/high_speed_input_guard.h - High-speed typing/backspace degradation guard
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

struct HighSpeedInputConfig {
    bool enabled = true;
    int lengthThreshold = 8;          // composition length >= this value allows degradation
    int windowSize = 5;               // number of recent same-kind event intervals
    int inputDecisionCount = 3;       // recent input intervals used by median check
    int backspaceDecisionCount = 4;   // recent backspace intervals used by median check
    int frequencyThresholdMs = 60;    // input median must be strictly below this
    int backspaceFrequencyThresholdMs = 60; // backspace median threshold
    int inputResumeDelayMs = 100;     // full candidate pass after input-speed burst
    int backspaceResumeDelayMs = 140; // full candidate pass after backspace-speed burst

    // Returns a sanitized configuration with the public constraints applied.
    HighSpeedInputConfig normalized() const {
        HighSpeedInputConfig result;
        result.enabled = enabled;
        result.lengthThreshold = ClampInt(lengthThreshold, 1, 100000);
        result.windowSize = ClampInt(windowSize, 1, 32);
        result.inputDecisionCount =
            ClampInt(inputDecisionCount, 1, result.windowSize);
        result.backspaceDecisionCount =
            ClampInt(backspaceDecisionCount, 1, result.windowSize);
        result.frequencyThresholdMs = ClampInt(frequencyThresholdMs, 1, 10000);
        result.backspaceFrequencyThresholdMs =
            ClampInt(backspaceFrequencyThresholdMs, 1, 10000);
        result.inputResumeDelayMs = ClampInt(inputResumeDelayMs, 1, 10000);
        result.backspaceResumeDelayMs =
            ClampInt(backspaceResumeDelayMs, 1, 10000);
        return result;
    }

private:
    static int ClampInt(int value, int low, int high) {
        return std::max(low, std::min(value, high));
    }
};

class HighSpeedInputGuard {
public:
    enum class EventKind : int {
        Input = 0,
        Backspace = 1,
    };

    struct Decision {
        bool degraded = false;
        bool enteredDegradation = false;
        int resumeDelayMs = 0;
    };

    explicit HighSpeedInputGuard(HighSpeedInputConfig config = {}) {
        setConfig(config);
    }

    // Reconfiguring starts a fresh measurement window so stale intervals from
    // the previous thresholds cannot influence the new configuration.
    void setConfig(const HighSpeedInputConfig& config) {
        m_config = config.normalized();
        ClearState();
    }

    const HighSpeedInputConfig& config() const { return m_config; }

    // compositionLength: current length after applying the input/delete.
    Decision onEvent(std::int64_t nowMs,
                     EventKind eventKind,
                     std::size_t compositionLength) {
        return onEvent(nowMs, static_cast<int>(eventKind), compositionLength);
    }

    // eventKind: 0 = input, 1 = backspace/delete. Only these events participate.
    Decision onEvent(std::int64_t nowMs,
                     int eventKind,
                     std::size_t compositionLength) {
        Decision decision;
        if (!m_config.enabled) {
            ClearState();
            return decision;
        }
        if (eventKind != InputKind && eventKind != BackspaceKind) {
            decision.degraded = m_degraded;
            if (m_degraded) decision.resumeDelayMs = m_currentResumeDelayMs;
            return decision;
        }

        if (compositionLength <
            static_cast<std::size_t>(m_config.lengthThreshold)) {
            // Below the length floor no degradation may exist, but the recent
            // intervals still describe the typing run. Keep measuring them so
            // crossing the floor can use the immediately preceding keystrokes;
            // the length precondition above still prevents early degradation.
            ClearDegradation();
            ReturnToFullPathIfNeeded(decision);
            if (m_lastEventKind != NoKind && m_lastEventKind != eventKind) {
                ClearKindWindows();
            }
            m_lastEventKind = eventKind;
            KindState& state = m_kinds[static_cast<std::size_t>(eventKind)];
            if (!state.hasLast) {
                state.lastTimestampMs = nowMs;
                state.hasLast = true;
            } else {
                const std::int64_t interval =
                    IntervalSince(state.lastTimestampMs, nowMs);
                state.lastTimestampMs = nowMs;
                if (interval >=
                    static_cast<std::int64_t>(FrequencyThresholdFor(eventKind))) {
                    ClearKindWindows();
                    state.lastTimestampMs = nowMs;
                    state.hasLast = true;
                } else {
                    state.PushInterval(interval, m_config.windowSize);
                }
            }
            return decision;
        }

        // An event of the other kind breaks continuity for both kinds. The
        // incoming run starts with a fresh interval window.
        if (m_lastEventKind != NoKind && m_lastEventKind != eventKind) {
            ClearKindWindows();
        }
        m_lastEventKind = eventKind;

        KindState& state = m_kinds[static_cast<std::size_t>(eventKind)];
        if (!state.hasLast) {
            state.lastTimestampMs = nowMs;
            state.hasLast = true;
        } else {
            std::int64_t interval = 0;
            if (nowMs >= state.lastTimestampMs) {
                const std::uint64_t delta =
                    static_cast<std::uint64_t>(nowMs) -
                    static_cast<std::uint64_t>(state.lastTimestampMs);
                interval = delta >
                                   static_cast<std::uint64_t>(
                                       std::numeric_limits<std::int64_t>::max())
                               ? std::numeric_limits<std::int64_t>::max()
                               : static_cast<std::int64_t>(delta);
            }
            // A slow interval ends the current burst immediately. This is
            // what makes "fast burst, pause, then slowly append one letter"
            // return to the full candidate path without waiting for a second
            // debounce cycle. It is a continuity reset, not a single-event
            // frequency decision: re-entering still requires decisionCount
            // fresh fast intervals below the threshold.
            const int threshold = FrequencyThresholdFor(eventKind);
            if (interval >= static_cast<std::int64_t>(threshold)) {
                // A slow interval ends the burst. Exit degradation now and
                // discard stale fast samples; this is the "slow single append"
                // acceptance path and runs the full candidate flow immediately.
                ClearKindWindows();
                state.lastTimestampMs = nowMs;
                state.hasLast = true;
                ClearDegradation();
                m_lastEventKind = eventKind;
                return decision;
            }

            // Timestamp regression behaves like a same-millisecond event.
            state.lastTimestampMs = nowMs;
            state.PushInterval(interval, m_config.windowSize);
        }

        if (!m_degraded &&
            state.MeetsDecisionRule(m_config, eventKind, compositionLength)) {
            m_degraded = true;
            decision.enteredDegradation = true;
        }

        if (m_degraded) {
            m_currentResumeDelayMs = ResumeDelayFor(eventKind);
            const std::int64_t delay = m_currentResumeDelayMs;
            const std::int64_t maxTimestamp =
                std::numeric_limits<std::int64_t>::max();
            m_resumeDeadlineMs =
                nowMs > maxTimestamp - delay ? maxTimestamp : nowMs + delay;
            decision.degraded = true;
            decision.resumeDelayMs = m_currentResumeDelayMs;
        }
        return decision;
    }

    // Returns 0 when no resume is pending and also when the deadline has
    // elapsed. While pending, returns the remaining delay in milliseconds.
    // This method never mutates the guard.
    int pendingResumeMs(std::int64_t nowMs) const {
        if (!m_degraded) {
            return 0;
        }
        if (nowMs >= m_resumeDeadlineMs) {
            return 0;
        }
        const std::int64_t remaining = m_resumeDeadlineMs - nowMs;
        if (remaining > std::numeric_limits<int>::max()) {
            return std::numeric_limits<int>::max();
        }
        return static_cast<int>(remaining);
    }

    // Returns true and exits degradation only once the deadline has elapsed.
    // Successful resume also discards the burst's interval window. Otherwise
    // one slow event after a pause could immediately re-enter degradation
    // using stale rapid intervals from before the full candidate refresh.
    bool tryResume(std::int64_t nowMs) {
        if (!m_degraded || nowMs < m_resumeDeadlineMs) {
            return false;
        }
        ClearState();
        return true;
    }

    void reset() { ClearState(); }

    bool degraded() const { return m_degraded; }

private:
    static constexpr int InputKind = 0;
    static constexpr int BackspaceKind = 1;
    static constexpr int KindCount = 2;
    static constexpr int NoKind = -1;

    struct KindState {
        std::array<std::int64_t, 32> intervals{};
        int intervalCount = 0;
        bool hasLast = false;
        std::int64_t lastTimestampMs = 0;

        void Reset() {
            intervalCount = 0;
            hasLast = false;
            lastTimestampMs = 0;
        }

        void PushInterval(std::int64_t interval, int capacity) {
            capacity = std::max(1, std::min(capacity, 32));
            if (intervalCount < capacity) {
                intervals[static_cast<std::size_t>(intervalCount)] = interval;
                ++intervalCount;
                return;
            }
            for (int i = 1; i < capacity; ++i) {
                intervals[static_cast<std::size_t>(i - 1)] =
                    intervals[static_cast<std::size_t>(i)];
            }
            intervals[static_cast<std::size_t>(capacity - 1)] = interval;
        }

        bool MeetsDecisionRule(const HighSpeedInputConfig& config,
                               int kind,
                               std::size_t compositionLength) const {
            const int decisionCount =
                kind == InputKind ? config.inputDecisionCount
                                  : config.backspaceDecisionCount;
            const int frequencyThreshold =
                kind == InputKind ? config.frequencyThresholdMs
                                  : config.backspaceFrequencyThresholdMs;
            if (compositionLength <
                    static_cast<std::size_t>(config.lengthThreshold) ||
                intervalCount < decisionCount) {
                return false;
            }
            std::array<std::int64_t, 32> sorted{};
            const int begin = intervalCount - decisionCount;
            for (int i = 0; i < decisionCount; ++i) {
                sorted[static_cast<std::size_t>(i)] =
                    intervals[static_cast<std::size_t>(begin + i)];
            }
            std::sort(sorted.begin(),
                      sorted.begin() +
                          static_cast<std::ptrdiff_t>(decisionCount));

            const int middle = decisionCount / 2;
            double median = 0.0;
            if (decisionCount % 2 != 0) {
                median =
                    static_cast<double>(sorted[static_cast<std::size_t>(middle)]);
            } else {
                median =
                    (static_cast<double>(
                         sorted[static_cast<std::size_t>(middle - 1)]) +
                     static_cast<double>(
                         sorted[static_cast<std::size_t>(middle)])) /
                    2.0;
            }
            return median < static_cast<double>(frequencyThreshold);
        }
    };

    static std::int64_t IntervalSince(std::int64_t lastMs, std::int64_t nowMs) {
        if (nowMs < lastMs) return 0;
        const std::uint64_t delta = static_cast<std::uint64_t>(nowMs) -
                                    static_cast<std::uint64_t>(lastMs);
        return delta > static_cast<std::uint64_t>(
                            std::numeric_limits<std::int64_t>::max())
                   ? std::numeric_limits<std::int64_t>::max()
                   : static_cast<std::int64_t>(delta);
    }

    void ReturnToFullPathIfNeeded(Decision& decision) {
        if (!m_degraded) return;
        ClearDegradation();
        decision.degraded = false;
        decision.resumeDelayMs = 0;
    }

    int ResumeDelayFor(int eventKind) const {
        return eventKind == BackspaceKind ? m_config.backspaceResumeDelayMs
                                          : m_config.inputResumeDelayMs;
    }

    int FrequencyThresholdFor(int eventKind) const {
        return eventKind == BackspaceKind
                   ? m_config.backspaceFrequencyThresholdMs
                   : m_config.frequencyThresholdMs;
    }

    void ClearDegradation() {
        m_degraded = false;
        m_currentResumeDelayMs = 0;
        m_resumeDeadlineMs = 0;
    }

    void ClearKindWindows() {
        for (auto& state : m_kinds) {
            state.Reset();
        }
    }

    void ClearState() {
        ClearKindWindows();
        m_lastEventKind = NoKind;
        ClearDegradation();
    }

    HighSpeedInputConfig m_config;
    std::array<KindState, KindCount> m_kinds{};
    int m_lastEventKind = NoKind;
    bool m_degraded = false;
    int m_currentResumeDelayMs = 0;
    std::int64_t m_resumeDeadlineMs = 0;
};