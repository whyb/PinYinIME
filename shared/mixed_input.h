// shared/mixed_input.h — Pure mixed-pinyin input normalization for Service/decoder.
#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct MixedInput {
    std::string raw;                    // lowercase a-z, no apostrophes
    std::vector<uint32_t> boundaries;   // explicit boundaries at raw byte offsets
    std::string encoded;                // normalized lowercase input with apostrophes
};

// Accepts ASCII letters and apostrophes. Uppercase is normalized to lowercase.
// Apostrophes encode explicit syllable boundaries; leading, repeated and trailing
// boundaries are ignored. Invalid characters or empty input make the call fail.
inline bool ParseMixedInput(std::string_view encoded, MixedInput* out,
                            std::string* error = nullptr) {
    if (out) {
        out->raw.clear();
        out->boundaries.clear();
        out->encoded.clear();
    }
    if (!out) {
        if (error) *error = "mixed input output is null";
        return false;
    }

    bool pendingBoundary = false;
    out->raw.reserve(encoded.size());
    std::vector<uint32_t> boundaries;
    for (unsigned char rawChar : encoded) {
        if (rawChar == '\'') {
            if (!out->raw.empty()) pendingBoundary = true;
            continue;
        }
        unsigned char lowered = rawChar;
        if (lowered >= 'A' && lowered <= 'Z') {
            lowered = static_cast<unsigned char>(lowered - 'A' + 'a');
        }
        if (lowered < 'a' || lowered > 'z') {
            if (error) *error = "mixed input contains a non-letter character";
            out->raw.clear();
            out->boundaries.clear();
            out->encoded.clear();
            return false;
        }
        if (pendingBoundary) {
            boundaries.push_back(static_cast<uint32_t>(out->raw.size()));
            pendingBoundary = false;
        }
        out->raw.push_back(static_cast<char>(lowered));
    }

    if (out->raw.empty()) {
        if (error) *error = "mixed input is empty";
        return false;
    }

    out->boundaries = std::move(boundaries);
    out->encoded.reserve(out->raw.size() + out->boundaries.size());
    size_t boundaryIndex = 0;
    for (size_t i = 0; i < out->raw.size(); ++i) {
        if (boundaryIndex < out->boundaries.size() &&
            out->boundaries[boundaryIndex] == i) {
            out->encoded.push_back('\'');
            ++boundaryIndex;
        }
        out->encoded.push_back(out->raw[i]);
    }
    return true;
}