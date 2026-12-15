// shared/hot_dict.h — Hot word cache for fast prefix completion
//
// Preloads the top-N most frequent multi-character words from
// rime-ice base.dict.yaml as a compact in-memory array. Each entry
// stores (concatenated pinyin, word, frequency). On query, a linear
// scan over ~150K entries finds all words whose pinyin starts with
// the given prefix — typically in a few hundred microseconds.
//
// Complements dict.bin by providing fast, frequency-sorted completion
// for partial pinyin input.
//
// File format (hotwords.bin):
//   uint32_t  count
//   per entry:
//     uint16_t  pyLen     — concatenated pinyin UTF-8 length
//     char      pinyin[]  — concatenated pinyin (no spaces, no null)
//     uint16_t  wordLen   — word UTF-8 length
//     char      word[]    — word text (no null)
//     int32_t   freq      — frequency
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>

class HotWordCache {
public:
    struct Entry {
        std::string pinyin;  // concatenated, e.g. "nihao"
        std::string word;
        int32_t     freq;
    };

    HotWordCache() = default;

    bool load(const char* path) {
        clear();
        FILE* f = fopen(path, "rb");
        if (!f) return false;

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size < 4) { fclose(f); return false; }

        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        if (fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
            fclose(f); return false;
        }
        fclose(f);
        return loadBytes(bytes.data(), bytes.size());
    }

    // Strictly parse a complete in-memory image. Any truncation, malformed
    // length, or trailing garbage rejects the entire cache instead of silently
    // serving a partially decoded old file.
    bool loadBytes(const void* data, size_t size) {
        clear();
        if (!data || size < 4) return false;
        m_data.assign(static_cast<const uint8_t*>(data),
                      static_cast<const uint8_t*>(data) + size);

        const uint8_t* p = m_data.data();
        const uint8_t* end = p + m_data.size();
        uint32_t count = 0;
        memcpy(&count, p, sizeof(count));
        p += 4;
        if (count == 0 || count > (m_data.size() - 4) / 8) {
            clear();
            return false;
        }

        m_count = count;
        m_entries.reserve(m_count);
        for (uint32_t i = 0; i < m_count; ++i) {
            if (end - p < 2) { clear(); return false; }
            uint16_t pyLen = 0;
            memcpy(&pyLen, p, sizeof(pyLen));
            p += 2;
            if (pyLen == 0 || end - p < pyLen + 2) { clear(); return false; }
            std::string py((const char*)p, pyLen); p += pyLen;

            uint16_t wLen = 0;
            memcpy(&wLen, p, sizeof(wLen));
            p += 2;
            if (wLen == 0 || end - p < wLen + 4) { clear(); return false; }
            std::string w((const char*)p, wLen); p += wLen;

            int32_t f = 0;
            memcpy(&f, p, sizeof(f));
            p += 4;
            // Only keep multi-character words (skip single chars — dict covers them)
            if (w.size() > 3) {  // UTF-8: 1 Chinese char = 3 bytes
                m_entries.push_back({py, w, f});
            }
        }
        if (p != end || m_entries.empty()) {
            clear();
            return false;
        }
        return true;
    }

    void clear() {
        m_data.clear();
        m_entries.clear();
        m_count = 0;
    }

    bool isLoaded() const { return !m_entries.empty(); }
    size_t count() const { return m_entries.size(); }

    // Find words whose concatenated pinyin starts with `prefix`.
    // Results are frequency-sorted and limited to `maxResults` (0 = no limit).
    std::vector<std::pair<std::string, int>> query(const std::string& prefix,
                                                    size_t maxResults = 32) const {
        std::vector<std::pair<std::string, int>> out;
        if (!isLoaded() || prefix.empty()) return out;

        // Linear scan — ~150K entries × ~10 bytes avg pinyin = fast
        for (auto& e : m_entries) {
            if (e.pinyin.size() >= prefix.size() &&
                memcmp(e.pinyin.data(), prefix.data(), prefix.size()) == 0) {
                out.emplace_back(e.word, e.freq);
            }
        }

        std::sort(out.begin(), out.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });
        if (maxResults > 0 && out.size() > maxResults) out.resize(maxResults);
        return out;
    }

private:
    std::vector<uint8_t> m_data;    // raw file buffer
    std::vector<Entry>   m_entries; // parsed entries (multi-char only)
    uint32_t             m_count = 0;
};
