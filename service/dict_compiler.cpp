// service/dict_compiler.cpp — Offline dictionary compiler (sorted array version)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <iterator>
#include <string_view>
#include <cmath>
#include <limits>
#include <fstream>
#include <cctype>

#include "../shared/dict_binary.h"
#include "../shared/dictionary_build.h"
#include "../shared/pinyin_syllables.h"
#include "../shared/professional_dictionaries.h"
#include "mixed_index_builder.h"

inline int utf8CharCount(const std::string& s) {
    int count = 0;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0x80) == 0) i += 1;
        else if ((c & 0xE0) == 0xC0) i += 2;
        else if ((c & 0xF0) == 0xE0) i += 3;
        else if ((c & 0xF8) == 0xF0) i += 4;
        else i += 1;
        count++;
    }
    return count;
}
inline std::vector<std::string> utf8SplitChars(const std::string& s) {
    std::vector<std::string> chars;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        chars.push_back(s.substr(i, len)); i += len;
    }
    return chars;
}
struct RawEntry {
    std::string pinyin;
    std::string word;
    int32_t freq = 0;
    std::array<uint16_t, 16> syllable_ids{};
    uint8_t syllable_count = 0;
    bool full_pinyin = false;
};
using CharPinyinMap = std::unordered_map<std::string, std::vector<std::pair<std::string, int>>>;
static int g_maxChars = kPinyinDictionaryMaxChars;
static int g_phraseMinFreq = 500;

static std::string trimAscii(std::string value) {
    while (!value.empty() &&
           (value.back() == '\r' || value.back() == '\n' || value.back() == ' ' || value.back() == '\t')) {
        value.pop_back();
    }
    size_t first = 0;
    while (first < value.size() && (value[first] == ' ' || value[first] == '\t')) ++first;
    return first == 0 ? value : value.substr(first);
}

static std::string asciiLower(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

static bool ParseSyllablePattern(const std::string& variant,
                                 std::array<uint16_t, 16>& ids,
                                 uint8_t& count) {
    count = 0;
    std::string token;
    auto flush = [&]() -> bool {
        if (token.empty()) return true;
        auto it = std::lower_bound(
            std::begin(pinyin_syllables::kSyllables),
            std::end(pinyin_syllables::kSyllables), token,
            [](std::string_view left, const std::string& right) {
                return left < right;
            });
        if (it == std::end(pinyin_syllables::kSyllables) || *it != token) return false;
        if (count >= kPinyinDictionaryMaxChars) return false;
        ids[count++] = static_cast<uint16_t>(
            std::distance(std::begin(pinyin_syllables::kSyllables), it));
        token.clear();
        return true;
    };
    for (char ch : variant) {
        if (ch == ' ' || ch == '\'') {
            if (!flush()) return false;
        } else {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            if (ch < 'a' || ch > 'z') return false;
            token.push_back(ch);
        }
    }
    if (!flush()) return false;
    return count > 0;
}
static bool asciiAlphaOnly(const std::string& value) {
    if (value.empty()) return false;
    for (unsigned char ch : value) {
        if (ch < 'a' || ch > 'z') return false;
    }
    return true;
}

// Reverse dictionaries use "candidate <TAB> input [<TAB> weight]".
// No weight is deliberately stored as 0, distinct from an explicit weight.
static int loadReverseTableFile(const std::string& fp, bool yamlHeader,
                                std::vector<RawEntry>& out) {
    std::ifstream f(fp, std::ios::binary);
    if (!f.is_open()) return 0;
    bool inData = !yamlHeader;
    int count = 0;
    std::string line;
    while (std::getline(f, line)) {
        line = trimAscii(std::move(line));
        if (line.empty()) continue;
        if (yamlHeader) {
            if (line == "---") { inData = false; continue; }
            if (line == "...") { inData = true; continue; }
        }
        if (!inData || line[0] == '#') continue;
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        std::string candidate = trimAscii(line.substr(0, t1));
        std::string rest = line.substr(t1 + 1);
        size_t t2 = rest.find('\t');
        std::string code = asciiLower(trimAscii(
            t2 == std::string::npos ? rest : rest.substr(0, t2)));
        int32_t weight = 0;
        if (t2 != std::string::npos) {
            try { weight = std::stoi(trimAscii(rest.substr(t2 + 1))); }
            catch (...) { weight = 0; }
        }
        if (candidate.empty() || !asciiAlphaOnly(code)) continue;
        out.push_back({code, candidate, weight});
        ++count;
    }
    return count;
}

static std::string wideToUtf8(const wchar_t* value) {
    if (!value || !value[0]) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, value, -1,
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) return {};
    std::string out(static_cast<size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1, out.data(), bytes,
                        nullptr, nullptr);
    return out;
}

static std::string joinPathUtf8(const std::string& left, const std::string& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    std::string out = left;
    if (out.back() != '\\' && out.back() != '/') out.push_back('\\');
    size_t first = right.find_first_not_of("\\/");
    if (first != std::string::npos) out.append(right.substr(first));
    return out;
}

static bool ParseProfessionalPinyin(const std::string& raw,
                                    std::string* canonicalKey,
                                    std::string* originalKey) {
    if (!canonicalKey || !originalKey) return false;
    canonicalKey->clear();
    originalKey->clear();
    std::string token;
    auto flush = [&]() -> bool {
        if (token.empty()) return true;
        std::string original = asciiLower(token);
        token.clear();
        std::string canonical = original;
        // WhybPinyinDict uses the common ASCII transliteration lue/nue;
        // PinyinIME's canonical syllable table uses lve/nve.
        if (canonical == "lue") canonical = "lve";
        else if (canonical == "nue") canonical = "nve";
        if (!pinyin_syllables::IsSyllable(canonical)) return false;
        originalKey->append(original);
        canonicalKey->append(canonical);
        return true;
    };
    for (char ch : raw) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isspace(uch)) {
            if (!flush()) return false;
        } else if (ch >= 'A' && ch <= 'Z') {
            token.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else if (ch >= 'a' && ch <= 'z') {
            token.push_back(ch);
        } else {
            return false;
        }
    }
    return flush() && !canonicalKey->empty() && !originalKey->empty();
}

// WhybPinyinDict schema: header word<TAB>pinyin, then one phrase per line.
// The second column is space-separated untoned pinyin with no frequency field.
static int loadProfessionalTsvFile(const std::string& path,
                                   std::vector<RawEntry>& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        fprintf(stderr, "ERROR: cannot open professional dictionary %s\n", path.c_str());
        return 0;
    }
    std::string line;
    if (!std::getline(file, line)) {
        fprintf(stderr, "ERROR: empty professional dictionary %s\n", path.c_str());
        return 0;
    }
    if (line.size() >= 3 &&
        static_cast<unsigned char>(line[0]) == 0xEF &&
        static_cast<unsigned char>(line[1]) == 0xBB &&
        static_cast<unsigned char>(line[2]) == 0xBF) {
        line.erase(0, 3);
    }
    line = trimAscii(std::move(line));
    if (asciiLower(line) != "word\tpinyin") {
        fprintf(stderr, "ERROR: invalid header in %s (expected word<TAB>pinyin)\n",
                path.c_str());
        return 0;
    }

    int count = 0;
    int lineNumber = 1;
    while (std::getline(file, line)) {
        ++lineNumber;
        line = trimAscii(std::move(line));
        if (line.empty()) continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || line.find('\t', tab + 1) != std::string::npos) {
            fprintf(stderr, "ERROR: %s:%d expected exactly two TSV fields\n",
                    path.c_str(), lineNumber);
            return 0;
        }
        const std::string word = trimAscii(line.substr(0, tab));
        const std::string pinyin = trimAscii(line.substr(tab + 1));
        if (word.empty() || pinyin.empty()) {
            fprintf(stderr, "ERROR: %s:%d empty word or pinyin\n", path.c_str(), lineNumber);
            return 0;
        }
        if (utf8CharCount(word) > g_maxChars) {
            fprintf(stderr, "ERROR: %s:%d word exceeds max-chars=%d\n",
                    path.c_str(), lineNumber, g_maxChars);
            return 0;
        }
        std::string canonicalKey;
        std::string originalKey;
        if (!ParseProfessionalPinyin(pinyin, &canonicalKey, &originalKey)) {
            fprintf(stderr, "ERROR: %s:%d invalid pinyin '%s'\n",
                    path.c_str(), lineNumber, pinyin.c_str());
            return 0;
        }
        constexpr int32_t kProfessionalBaseFrequency = 500;
        out.push_back({canonicalKey, word, kProfessionalBaseFrequency});
        // Keep the source spelling as an additional exact key so a user who
        // types lue/nue still sees the entry even though IME segmentation uses
        // lve/nve.
        if (originalKey != canonicalKey) {
            out.push_back({originalKey, word, kProfessionalBaseFrequency});
        }
        ++count;
    }
    if (count == 0) {
        fprintf(stderr, "ERROR: professional dictionary contains no rows: %s\n",
                path.c_str());
    }
    return count;
}

static bool writeDictionary(const std::string& output,
                            std::vector<RawEntry>& all,
                            const char* label) {
    std::unordered_map<std::string, std::vector<std::pair<std::string, int32_t>>> grp;
    for (const auto& e : all) grp[e.pinyin].push_back({e.word, e.freq});
    for (auto& kv : grp) {
        auto& vec = kv.second;
        std::unordered_map<std::string, int32_t> best;
        for (const auto& p : vec) {
            auto it = best.find(p.first);
            if (it == best.end() || p.second > it->second) best[p.first] = p.second;
        }
        vec.clear();
        for (const auto& p : best) vec.push_back(p);
        std::stable_sort(vec.begin(), vec.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
    }

    std::vector<std::string> keys;
    keys.reserve(grp.size());
    for (const auto& kv : grp) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());

    std::unordered_map<std::string, uint32_t> strMap;
    std::vector<char> strPool;
    auto intern = [&](const std::string& word) -> uint32_t {
        auto it = strMap.find(word);
        if (it != strMap.end()) return it->second;
        uint32_t offset = static_cast<uint32_t>(strPool.size());
        strPool.insert(strPool.end(), word.begin(), word.end());
        strPool.push_back('\0');
        strMap[word] = offset;
        return offset;
    };

    std::vector<uint32_t> keyOffsets;
    std::vector<uint32_t> keyStarts;
    std::vector<uint32_t> keyCounts;
    std::vector<DictFileEntry> entries;
    std::vector<char> keyPool;
    uint32_t maxKeyBytes = 0;
    for (const auto& key : keys) {
        keyOffsets.push_back(static_cast<uint32_t>(keyPool.size()));
        keyPool.insert(keyPool.end(), key.begin(), key.end());
        keyPool.push_back('\0');
        keyStarts.push_back(static_cast<uint32_t>(entries.size()));
        const auto& values = grp[key];
        keyCounts.push_back(static_cast<uint32_t>(values.size()));
        maxKeyBytes = (std::max)(maxKeyBytes, static_cast<uint32_t>(key.size()));
        for (const auto& value : values) {
            entries.push_back({intern(value.first), value.second});
        }
    }

    const uint32_t kiOff = sizeof(DictFileHeader);
    const uint32_t ksOff = kiOff + static_cast<uint32_t>(keyOffsets.size() * 4);
    const uint32_t kcOff = ksOff + static_cast<uint32_t>(keyStarts.size() * 4);
    const uint32_t eiOff = kcOff + static_cast<uint32_t>(keyCounts.size() * 4);
    const uint32_t kpOff = eiOff + static_cast<uint32_t>(entries.size() * sizeof(DictFileEntry));
    const uint32_t spOff = kpOff + static_cast<uint32_t>(keyPool.size());
    const uint32_t total = spOff + static_cast<uint32_t>(strPool.size());

    std::vector<uint8_t> buffer(total, 0);
    DictFileHeader* header = reinterpret_cast<DictFileHeader*>(buffer.data());
    memset(header, 0, sizeof(DictFileHeader));
    header->magic = DICT_BIN_MAGIC;
    header->version = 3;
    header->total_file_size = total;
    header->root_base = static_cast<uint32_t>(keys.size());
    header->entry_count = static_cast<uint32_t>(entries.size());
    header->string_pool_offset = spOff;
    header->string_pool_size = static_cast<uint32_t>(strPool.size());
    header->base_array_offset = kiOff;
    header->check_array_offset = ksOff;
    header->entry_offset_array_offset = kcOff;
    header->entry_index_offset = eiOff;
    header->reserved[0] = kpOff;
    header->reserved[1] = static_cast<uint32_t>(keyPool.size());
    header->reserved[2] = maxKeyBytes;

    if (!keyOffsets.empty()) memcpy(buffer.data() + kiOff, keyOffsets.data(), keyOffsets.size() * 4);
    if (!keyStarts.empty()) memcpy(buffer.data() + ksOff, keyStarts.data(), keyStarts.size() * 4);
    if (!keyCounts.empty()) memcpy(buffer.data() + kcOff, keyCounts.data(), keyCounts.size() * 4);
    if (!entries.empty()) memcpy(buffer.data() + eiOff, entries.data(), entries.size() * sizeof(DictFileEntry));
    if (!keyPool.empty()) memcpy(buffer.data() + kpOff, keyPool.data(), keyPool.size());
    if (!strPool.empty()) memcpy(buffer.data() + spOff, strPool.data(), strPool.size());

    FILE* file = fopen(output.c_str(), "wb");
    if (!file) {
        fprintf(stderr, "ERROR: cannot create %s\n", output.c_str());
        return false;
    }
    bool ok = fwrite(buffer.data(), 1, total, file) == total;
    if (fflush(file) != 0) ok = false;
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        DeleteFileA(output.c_str());
        fprintf(stderr, "ERROR: cannot write %s\n", output.c_str());
        return false;
    }
    printf("%s: keys=%zu entries=%zu size=%u bytes\n", label, keys.size(), entries.size(), total);
    return true;
}

static bool compileProfessionalDictionarySet(const std::string& inputDir,
                                             const std::string& outputDir) {
    if (outputDir.empty()) {
        fprintf(stderr, "ERROR: professional output directory is empty\n");
        return false;
    }
    if (!CreateDirectoryA(outputDir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        fprintf(stderr, "ERROR: cannot create professional output directory %s\n",
                outputDir.c_str());
        return false;
    }
    for (size_t i = 0; i < kProfessionalDictionaryCount; ++i) {
        const ProfessionalDictionaryInfo& info = kProfessionalDictionaries[i];
        const std::string source = joinPathUtf8(inputDir, wideToUtf8(info.sourceFileName));
        const std::string target = joinPathUtf8(outputDir, wideToUtf8(info.compiledFileName));
        std::vector<RawEntry> entries;
        const int rows = loadProfessionalTsvFile(source, entries);
        if (rows <= 0) return false;
        if (!writeDictionary(target, entries, wideToUtf8(info.compiledFileName).c_str())) {
            return false;
        }
        printf("  [%02zu/%02zu] %s: %d rows\n", i + 1,
               kProfessionalDictionaryCount, source.c_str(), rows);
    }
    printf("Compiled %zu professional dictionaries -> %s\n",
           kProfessionalDictionaryCount, outputDir.c_str());
    return true;
}

// rime-ice's tencent.dict.yaml omits readings and relies on the character table
// for automatic pinyin. Its header documents the rule we mirror here: readings
// below a 5:100 weight ratio are ignored, while all plausible readings at or
// above that ratio participate. Keeping only the most frequent reading made
// valid words disappear under another accepted pronunciation (for example,
// "碧血剑" was compiled only as bixiejian, never bixuejian).
static constexpr int kAutoPinyinWeightPercent = 5;
static constexpr std::size_t kMaxAutoPinyinVariants = 16;

struct AutoPinyinVariant {
    std::string pinyin;
    double score = 0.0;
};

static std::vector<std::pair<std::string, int>> plausibleReadings(
    const std::vector<std::pair<std::string, int>>& readings) {
    std::unordered_map<std::string, int> bestByPinyin;
    int maxWeight = 0;
    for (const auto& reading : readings) {
        if (reading.first.empty()) continue;
        auto inserted = bestByPinyin.emplace(reading.first, reading.second);
        if (!inserted.second && reading.second > inserted.first->second) {
            inserted.first->second = reading.second;
        }
        maxWeight = (std::max)(maxWeight, inserted.first->second);
    }
    if (maxWeight <= 0) return {};

    const int threshold = (std::max)(
        1, (maxWeight * kAutoPinyinWeightPercent + 99) / 100);
    std::vector<std::pair<std::string, int>> result;
    result.reserve(bestByPinyin.size());
    for (const auto& entry : bestByPinyin) {
        if (entry.second >= threshold) result.push_back(entry);
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        if (left.second != right.second) return left.second > right.second;
        return left.first < right.first;
    });
    return result;
}

// Beam generation keeps automatic readings bounded for long cells while still
// preserving every high-probability pronunciation combination. A full
// Cartesian product would explode for 16-character phrases.
std::vector<std::string> generatePinyinVariants(
    const std::string& word, const CharPinyinMap& charMap) {
    const auto chars = utf8SplitChars(word);
    if (chars.empty()) return {};

    std::vector<AutoPinyinVariant> beam(1);
    for (const auto& ch : chars) {
        std::vector<std::pair<std::string, int>> readings;
        auto it = charMap.find(ch);
        if (it != charMap.end()) readings = plausibleReadings(it->second);
        if (readings.empty()) {
            if ((unsigned char)ch[0] >= 128) return {};
            readings.push_back({ch, 0});
        }

        std::vector<AutoPinyinVariant> next;
        next.reserve(beam.size() * readings.size());
        for (const auto& prefix : beam) {
            for (const auto& reading : readings) {
                AutoPinyinVariant variant = prefix;
                if (!variant.pinyin.empty()) variant.pinyin += ' ';
                variant.pinyin += reading.first;
                variant.score += std::log1p(static_cast<double>(reading.second));
                next.push_back(std::move(variant));
            }
        }
        std::sort(next.begin(), next.end(), [](const auto& left, const auto& right) {
            if (left.score != right.score) return left.score > right.score;
            return left.pinyin < right.pinyin;
        });
        next.erase(std::unique(next.begin(), next.end(), [](const auto& left, const auto& right) {
            return left.pinyin == right.pinyin;
        }), next.end());
        if (next.size() > kMaxAutoPinyinVariants) next.resize(kMaxAutoPinyinVariants);
        beam = std::move(next);
    }

    std::vector<std::string> result;
    result.reserve(beam.size());
    for (auto& variant : beam) result.push_back(std::move(variant.pinyin));
    return result;
}

int loadRimeFile(const std::string& fp, bool addAbbrev, bool buildCharMap,
                 std::vector<RawEntry>& out, CharPinyinMap& cm,
                 std::vector<RawEntry>* deferredExplicit = nullptr) {
    std::ifstream f(fp); if (!f.is_open()) return 0;
    bool inData = false; int cnt = 0; std::string l;
    while (std::getline(f, l)) {
        if (l.empty()) continue; if (l == "...") { inData = true; continue; }
        if (l == "---") { inData = false; continue; } if (!inData || l[0] == '#') continue;
        size_t t1 = l.find('\t'); if (t1 == std::string::npos) continue;
        std::string w = l.substr(0, t1), r = l.substr(t1 + 1); if (w.empty()) continue;
        size_t t2 = r.find('\t'); std::string ps; int fr = 0;
        if (t2 == std::string::npos) {
            bool isF = true; for (char ch : r) if (!std::isdigit((unsigned char)ch)) { isF = false; break; }
            if (isF) { fr = std::stoi(r); ps = ""; } else { ps = r; fr = 0; }
        } else { ps = r.substr(0, t2); try { fr = std::stoi(r.substr(t2+1)); } catch(...) { fr = 0; } }
        if (fr <= 0) fr = 1;
        int cc = utf8CharCount(w);
        if (cc > g_maxChars) continue;

        // Explicit readings are preferred over auto-generated combinations.
        // Low-frequency auto-generated 4+ character phrases are filtered out
        // to keep dict.bin compact. Explicit low-frequency phrases are deferred
        // until all sources are parsed, then retained only when they extend an
        // established word (for example 江泽民 -> 江泽民传). This keeps
        // incremental completion useful without importing the entire long tail.
        const bool explicitPinyin = !ps.empty();
        const bool lowFrequencyPhrase = cc >= 4 && fr < g_phraseMinFreq;
        if (lowFrequencyPhrase && !explicitPinyin) continue;

        std::vector<std::string> pinyins;
        if (ps.empty()) pinyins = generatePinyinVariants(w, cm);
        else pinyins.push_back(std::move(ps));
        for (const std::string& variant : pinyins) {
            std::string pc;
            for (char ch : variant) if (ch != ' ' && ch != '\'') pc += ch;
            if (pc.empty()) continue;
            bool valid = true;
            for (char ch : pc) if (ch < 'a' || ch > 'z') { valid = false; break; }
            if (!valid) continue;
            std::array<uint16_t, 16> pattern_ids{};
            uint8_t pattern_count = 0;
            if (!ParseSyllablePattern(variant, pattern_ids, pattern_count) ||
                pattern_count != cc) {
                pattern_count = 0;
            }
            RawEntry full;
            full.pinyin = pc;
            full.word = w;
            full.freq = fr;
            full.syllable_ids = pattern_ids;
            full.syllable_count = pattern_count;
            full.full_pinyin = true;
            if (lowFrequencyPhrase) {
                if (deferredExplicit) deferredExplicit->push_back(std::move(full));
                continue;
            }
            out.push_back(std::move(full)); cnt++;
            if (addAbbrev && cc >= 2) {
                std::string ab; bool startOfSyllable = true;
                for (char ch : variant) {
                    if (ch == ' ') startOfSyllable = true;
                    else if (startOfSyllable) { ab += ch; startOfSyllable = false; }
                }
                if (!ab.empty() && ab != pc && ab.size() >= 2) {
                    bool abbrevValid = true;
                    for (char ch : ab) if (ch < 'a' || ch > 'z') { abbrevValid = false; break; }
                    if (abbrevValid) {
                        RawEntry abbrev;
                        abbrev.pinyin = ab;
                        abbrev.word = w;
                        abbrev.freq = (fr > 200 ? fr - 200 : 1);
                        out.push_back(std::move(abbrev));
                        cnt++;
                    }
                }
            }
            if (buildCharMap && cc == 1) cm[w].push_back({pc, fr});
        }
    }
    return cnt;
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        fprintf(stderr, "Usage: dict_compiler <indir> <out.bin> [--schema cn|en|mixed|mixed-csv] [--outdir DIR] [--max-chars N] [--phrase-min-freq N] [--hotwords N]\n");
        return 1;
    }
    std::string id = argv[1], op = argv[2];
    int hotCount = 0;
    std::string schema = "cn";
    std::string outDir;
    for (int i = 3; i < argc; ++i) {
        if (strcmp(argv[i], "--schema") == 0 && i + 1 < argc) {
            schema = argv[++i];
        } else if (strcmp(argv[i], "--outdir") == 0 && i + 1 < argc) {
            outDir = argv[++i];
        } else if (strcmp(argv[i], "--max-chars") == 0 && i + 1 < argc) {
            g_maxChars = atoi(argv[++i]); if (g_maxChars < 1) g_maxChars = 1;
        } else if (strcmp(argv[i], "--phrase-min-freq") == 0 && i + 1 < argc) {
            g_phraseMinFreq = atoi(argv[++i]); if (g_phraseMinFreq < 0) g_phraseMinFreq = 0;
        } else if (strcmp(argv[i], "--hotwords") == 0 && i + 1 < argc) {
            hotCount = atoi(argv[++i]); if (hotCount < 100) hotCount = 100;
        }
    }
    if (!id.empty() && id.back() != '\\' && id.back() != '/') id += '\\';
    if (schema == "professional") {
        const std::string outputDir = outDir.empty() ? op : outDir;
        return compileProfessionalDictionarySet(id, outputDir) ? 0 : 1;
    }
    if (schema == "en" || schema == "mixed" || schema == "mixed-csv") {
        if (schema == "mixed-csv") {
            const char* names[] = {
                "cn_en_abc.txt", "cn_en_double_pinyin.txt", "cn_en_flypy.txt",
                "cn_en_jiajia.txt", "cn_en_mspy.txt", "cn_en_sogou.txt",
                "cn_en_ziguang.txt"
            };
            for (const char* name : names) {
                std::string base = name;
                size_t dot = base.rfind('.');
                if (dot != std::string::npos) base.resize(dot);
                std::vector<RawEntry> entries;
                int loaded = loadReverseTableFile(id + name, false, entries);
                if (loaded == 0) {
                    fprintf(stderr, "ERROR: missing or empty source %s\n", name);
                    return 1;
                }
                std::string target = outDir.empty() ? base + ".bin" : outDir + "\\" + base + ".bin";
                if (!writeDictionary(target, entries, base.c_str())) return 1;
                printf("  %s: %d source rows\n", name, loaded);
            }
            printf("Done.\n");
            return 0;
        }
        std::vector<RawEntry> all;
        if (schema == "en") {
            const int mainRows = loadReverseTableFile(id + "en.dict.yaml", true, all);
            const int extRows = loadReverseTableFile(id + "en_ext.dict.yaml", true, all);
            if (mainRows == 0 || extRows == 0) {
                fprintf(stderr, "ERROR: missing or empty English source dictionary\n");
                return 1;
            }
        } else {
            if (loadReverseTableFile(id + "cn_en.txt", false, all) == 0) {
                fprintf(stderr, "ERROR: missing or empty cn_en.txt\n");
                return 1;
            }
        }
        std::string target = op;
        if (!outDir.empty()) {
            target = outDir + (schema == "en" ? "\\en_dict.bin" : "\\cn_en.bin");
        }
        return writeDictionary(target, all, schema == "en" ? "en_dict" : "cn_en") ? 0 : 1;
    }
    printf("Dict Compiler v3 (sorted array, max-chars=%d, phrase-min-freq=%d)\n",
           g_maxChars, g_phraseMinFreq);

    // Phase 1: Parse
    printf("[Phase1] Parsing...\n");
    std::vector<RawEntry> all; CharPinyinMap cm;
    std::vector<RawEntry> deferredExplicit;
    int n1 = loadRimeFile(id + "8105.dict.yaml", false, true, all, cm);
    int n2 = loadRimeFile(id + "41448.dict.yaml", false, true, all, cm);
    printf("  chars: %d+%d\n", n1, n2);
    int n3 = loadRimeFile(id + "base.dict.yaml", true, false, all, cm,
                          &deferredExplicit);
    int n4 = loadRimeFile(id + "ext.dict.yaml", true, false, all, cm,
                          &deferredExplicit);
    int n5 = loadRimeFile(id + "others.dict.yaml", true, false, all, cm,
                          &deferredExplicit);
    printf("  words: %d+%d+%d\n", n3, n4, n5);
    int n6 = loadRimeFile(id + "tencent.dict.yaml", true, false, all, cm,
                          &deferredExplicit);

    // Keep deferred explicit phrases that are one-character extensions of an
    // established word with a matching pinyin reading. Processing shorter
    // phrases first also permits chained extensions. Matching both text and
    // reading avoids retaining a phrase that shares a prefix word but assigns
    // it an unrelated pronunciation.
    std::unordered_map<std::string, std::vector<std::string>> establishedReadings;
    establishedReadings.reserve(all.size());
    for (const RawEntry& entry : all) {
        if (entry.freq >= g_phraseMinFreq) {
            establishedReadings[entry.word].push_back(entry.pinyin);
        }
    }
    std::sort(deferredExplicit.begin(), deferredExplicit.end(),
              [](const RawEntry& left, const RawEntry& right) {
                  const int leftChars = utf8CharCount(left.word);
                  const int rightChars = utf8CharCount(right.word);
                  if (leftChars != rightChars) return leftChars < rightChars;
                  if (left.word != right.word) return left.word < right.word;
                  return left.pinyin < right.pinyin;
              });
    size_t keptDeferred = 0;
    for (RawEntry& entry : deferredExplicit) {
        size_t cut = entry.word.size();
        while (cut > 0 &&
               (static_cast<unsigned char>(entry.word[cut - 1]) & 0xC0u) == 0x80u) {
            --cut;
        }
        if (cut > 0) --cut;
        if (cut == 0) continue;

        const std::string prefixWord = entry.word.substr(0, cut);
        const auto it = establishedReadings.find(prefixWord);
        if (it == establishedReadings.end()) continue;
        bool matchingReading = false;
        for (const std::string& reading : it->second) {
            if (reading.size() < entry.pinyin.size() &&
                entry.pinyin.compare(0, reading.size(), reading) == 0) {
                matchingReading = true;
                break;
            }
        }
        if (!matchingReading) continue;

        const std::string wordCopy = entry.word;
        const std::string pinyinCopy = entry.pinyin;
        all.push_back(std::move(entry));
        establishedReadings[wordCopy].push_back(pinyinCopy);
        ++keptDeferred;
    }
    printf("  tencent: %d  total: %zu  explicit extensions: %zu/%zu\n",
           n6, all.size(), keptDeferred, deferredExplicit.size());
    if (n1 == 0 || n2 == 0 || n3 == 0 || n4 == 0 || n5 == 0 || n6 == 0) {
        fprintf(stderr, "ERROR: missing or empty core dictionary source\n");
        return 1;
    }
    size_t fullPinyinRows = 0;
    size_t indexedPinyinRows = 0;
    for (const RawEntry& entry : all) {
        if (!entry.full_pinyin) continue;
        ++fullPinyinRows;
        if (entry.syllable_count > 0) ++indexedPinyinRows;
    }
    printf("  mixed pattern coverage: %zu/%zu full rows have unambiguous syllable boundaries\n",
           indexedPinyinRows, fullPinyinRows);
    if (indexedPinyinRows < fullPinyinRows) {
        printf("  NOTE: %zu full entries without a valid one-syllable-per-character pattern are omitted from dict_mixed.bin\n",
               fullPinyinRows - indexedPinyinRows);
    }

    // Phase 2: Group
    printf("[Phase2] Grouping...\n");
    std::unordered_map<std::string, std::vector<std::pair<std::string, int32_t>>> grp;
    for (auto& e : all) grp[e.pinyin].push_back({e.word, e.freq});
    for (auto& kv : grp) {
        auto& v = kv.second;
        std::unordered_map<std::string, int32_t> best;
        for (auto& p : v) {
            auto it = best.find(p.first);
            if (it == best.end() || p.second > it->second) best[p.first] = p.second;
        }
        v.clear(); for (auto& p : best) v.push_back(p);
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) {
            if (a.second != b.second) return a.second > b.second;
            return a.first < b.first;
        });
    }

    // Keep pointers to the full-pinyin entries that carry real syllable boundaries.
    // The final dict.bin entry index and word offset are assigned in Phase 3 below,
    // so the sidecar is bound to the exact v3 entries that this compiler writes.
    std::vector<const RawEntry*> mixedPatterns;
    mixedPatterns.reserve(all.size());
    for (const RawEntry& entry : all) {
        if (entry.full_pinyin && entry.syllable_count > 0) {
            mixedPatterns.push_back(&entry);
        }
    }
    std::sort(mixedPatterns.begin(), mixedPatterns.end(),
              [](const RawEntry* left, const RawEntry* right) {
        if (left->pinyin != right->pinyin) return left->pinyin < right->pinyin;
        if (left->word != right->word) return left->word < right->word;
        if (left->syllable_count != right->syllable_count) {
            return left->syllable_count < right->syllable_count;
        }
        for (size_t i = 0; i < left->syllable_count; ++i) {
            if (left->syllable_ids[i] != right->syllable_ids[i]) {
                return left->syllable_ids[i] < right->syllable_ids[i];
            }
        }
        return false;
    });

    // Phase 3: Build sorted key array + entry index + string pool
    printf("[Phase3] Building arrays...\n");
    std::vector<std::string> keys; keys.reserve(grp.size());
    for (auto& kv : grp) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());

    // String pool: dedup all words
    std::unordered_map<std::string, uint32_t> strMap;
    std::vector<char> strPool;
    auto intern = [&](const std::string& w) -> uint32_t {
        auto it = strMap.find(w);
        if (it != strMap.end()) return it->second;
        uint32_t off = (uint32_t)strPool.size();
        strPool.insert(strPool.end(), w.begin(), w.end()); strPool.push_back('\0');
        strMap[w] = off; return off;
    };

    // Build sorted index: for each key, store (start, count) in entry_index
    // Binary search uses a parallel array of pinyin strings (stored as offsets into a key pool)
    std::vector<uint32_t> keyOffsets;  // byte offset of each key in keyPool
    std::vector<uint32_t> keyStarts;   // start index in entry_index
    std::vector<uint32_t> keyCounts;   // count for this key
    std::vector<DictFileEntry> entries;
    std::vector<char> keyPool;
    std::vector<pinyin_mixed::MixedBuildEntry> mixedEntries;
    mixedEntries.reserve(mixedPatterns.size());

    struct FinalEntryView {
        const std::string* word = nullptr;
        uint32_t word_offset = 0;
        uint32_t source_entry_index = 0;
        int32_t frequency = 0;
    };
    std::vector<FinalEntryView> finalEntryViews;
    finalEntryViews.reserve(8);
    size_t patternCursor = 0;

    if (keys.size() > (std::numeric_limits<uint32_t>::max)()) {
        fprintf(stderr, "ERROR: dictionary has too many keys\n");
        return 1;
    }
    for (uint32_t keyIndex = 0; keyIndex < static_cast<uint32_t>(keys.size()); ++keyIndex) {
        const std::string& key = keys[keyIndex];
        keyOffsets.push_back((uint32_t)keyPool.size());
        keyPool.insert(keyPool.end(), key.begin(), key.end());
        keyPool.push_back('\0');

        auto& vec = grp[key];
        keyStarts.push_back((uint32_t)entries.size());
        keyCounts.push_back((uint32_t)vec.size());
        finalEntryViews.clear();
        for (auto& p : vec) {
            const uint32_t wordOffset = intern(p.first);
            const uint32_t entryIndex = (uint32_t)entries.size();
            entries.push_back({wordOffset, p.second});
            finalEntryViews.push_back({&p.first, wordOffset, entryIndex, p.second});
        }

        while (patternCursor < mixedPatterns.size() &&
               mixedPatterns[patternCursor]->pinyin < key) {
            ++patternCursor;
        }
        const size_t patternBegin = patternCursor;
        while (patternCursor < mixedPatterns.size() &&
               mixedPatterns[patternCursor]->pinyin == key) {
            ++patternCursor;
        }
        if (patternBegin == patternCursor || finalEntryViews.empty()) continue;
        std::sort(finalEntryViews.begin(), finalEntryViews.end(),
                  [](const FinalEntryView& left, const FinalEntryView& right) {
                      return *left.word < *right.word;
                  });
        for (size_t i = patternBegin; i < patternCursor; ++i) {
            const RawEntry* pattern = mixedPatterns[i];
            const auto ref = std::lower_bound(
                finalEntryViews.begin(), finalEntryViews.end(), pattern->word,
                [](const FinalEntryView& view, const std::string& word) {
                    return *view.word < word;
                });
            if (ref == finalEntryViews.end() || *ref->word != pattern->word) {
                continue;
            }
            pinyin_mixed::MixedBuildEntry mixed{};
            mixed.syllable_count = pattern->syllable_count;
            for (size_t syllable = 0; syllable < pattern->syllable_count; ++syllable) {
                mixed.syllables[syllable] = pattern->syllable_ids[syllable];
            }
            mixed.source_entry_index = ref->source_entry_index;
            mixed.word_offset = ref->word_offset;
            mixed.source_key_index = keyIndex;
            mixed.frequency = ref->frequency;
            mixedEntries.push_back(mixed);
        }
    }
    if (patternCursor != mixedPatterns.size()) {
        fprintf(stderr, "ERROR: internal mixed pattern/key mismatch\n");
        return 1;
    }
    uint32_t keyCount = (uint32_t)keys.size();
    uint32_t maxKeyBytes = 0;
    for (const auto& key : keys) { uint32_t len = (uint32_t)key.size(); if (len > maxKeyBytes) maxKeyBytes = len; }

    printf("  Keys: %u  Entries: %zu  Pool: %zu bytes\n", keyCount, entries.size(), strPool.size());

    // Phase 4: Write binary
    printf("[Phase4] Writing...\n");
    uint32_t hdrSize = 64;
    uint32_t kiSize  = keyCount * 4;        // keyOffsets[]
    uint32_t ksSize  = keyCount * 4;        // keyStarts[]
    uint32_t kcSize  = keyCount * 4;        // keyCounts[]
    uint32_t eiSize  = (uint32_t)entries.size() * 8;
    uint32_t kpSize  = (uint32_t)keyPool.size();
    uint32_t spSize  = (uint32_t)strPool.size();

    uint32_t kiOff  = hdrSize;
    uint32_t ksOff  = kiOff + kiSize;
    uint32_t kcOff  = ksOff + ksSize;
    uint32_t eiOff  = kcOff + kcSize;
    uint32_t kpOff  = eiOff + eiSize;
    uint32_t spOff  = kpOff + kpSize;
    uint32_t total  = spOff + spSize;

    std::vector<uint8_t> buf(total, 0);
    DictFileHeader* h = (DictFileHeader*)buf.data();
    memset(h, 0, 64);
    h->magic = DICT_BIN_MAGIC; h->version = 3;  // v3 = sorted array format
    h->total_file_size = total;
    h->root_base = keyCount;  // reuse as key_count
    h->state_count = 0;       // unused in v3
    h->entry_count = (uint32_t)entries.size();
    h->string_pool_offset = spOff;
    h->string_pool_size = spSize;
    h->base_array_offset = kiOff;        // key_offsets
    h->check_array_offset = ksOff;       // key_starts
    h->entry_offset_array_offset = kcOff; // key_counts
    h->entry_index_offset = eiOff;       // entry_index
    h->reserved[0] = kpOff;              // key_pool_offset
    h->reserved[1] = kpSize;             // key_pool_size
    h->reserved[2] = maxKeyBytes;        // maximum key length in bytes

    memcpy(buf.data() + kiOff, keyOffsets.data(), kiSize);
    memcpy(buf.data() + ksOff, keyStarts.data(), ksSize);
    memcpy(buf.data() + kcOff, keyCounts.data(), kcSize);
    memcpy(buf.data() + eiOff, entries.data(), eiSize);
    memcpy(buf.data() + kpOff, keyPool.data(), kpSize);
    memcpy(buf.data() + spOff, strPool.data(), spSize);

    const uint64_t dictChecksum = pinyin_mixed::Fnv1a64(buf.data(), buf.size());
    std::vector<uint8_t> mixedBuffer;
    pinyin_mixed::MixedBuildStats mixedStats;
    std::string mixedError;
    if (!pinyin_mixed::BuildMixedIndex(mixedEntries, *h, dictChecksum, &mixedBuffer,
                                        &mixedStats, &mixedError)) {
        fprintf(stderr, "ERROR: cannot build mixed index: %s\n", mixedError.c_str());
        return 1;
    }
    {
        pinyin_mixed::MixedIndexReader verify;
        std::string verifyError;
        if (!verify.attach(mixedBuffer.data(), mixedBuffer.size(),
                           buf.data(), buf.size(), &verifyError)) {
            fprintf(stderr, "ERROR: generated mixed index failed validation: %s\n",
                    verifyError.c_str());
            return 1;
        }
    }

    FILE* f = fopen(op.c_str(), "wb");
    if (!f) { fprintf(stderr, "ERROR: open\n"); return 1; }
    bool dictWriteOk = fwrite(buf.data(), 1, total, f) == total;
    if (fflush(f) != 0) dictWriteOk = false;
    if (fclose(f) != 0) dictWriteOk = false;
    if (!dictWriteOk) {
        DeleteFileA(op.c_str());
        fprintf(stderr, "ERROR: write\n");
        return 1;
    }
    printf("  Total: %.2f MB\n", total / (1024.0 * 1024.0));
    printf("Built: max-chars=%d phrase-min-freq=%d Keys=%u Entries=%zu Total=%u bytes (%.2f MB)\n",
           g_maxChars, g_phraseMinFreq, keyCount, entries.size(), total,
           total / (1024.0 * 1024.0));

    const std::string mixedPath = pinyin_mixed::DeriveMixedIndexPath(op);
    if (!pinyin_mixed::WriteMixedIndexFile(mixedPath, mixedBuffer.data(),
                                           mixedBuffer.size(), &mixedError)) {
        DeleteFileA(op.c_str());
        fprintf(stderr, "ERROR: cannot write mixed index %s: %s\n",
                mixedPath.c_str(), mixedError.c_str());
        return 1;
    }
    printf("  Mixed index: inputs=%llu unique=%llu skipped=%llu nodes=%llu edges=%llu terms=%llu bytes=%llu -> %s\n",
           static_cast<unsigned long long>(mixedStats.input_entries),
           static_cast<unsigned long long>(mixedStats.unique_entries),
           static_cast<unsigned long long>(mixedStats.skipped_invalid_sequence),
           static_cast<unsigned long long>(mixedStats.nodes),
           static_cast<unsigned long long>(mixedStats.edges),
           static_cast<unsigned long long>(mixedStats.terms),
           static_cast<unsigned long long>(mixedStats.file_bytes),
           mixedPath.c_str());

    // Phase 5: Hot words compilation (optional)
    if (hotCount > 0) {
        printf("[Phase5] Compiling top-%d hot words...\n", hotCount);

        // Collect multi-character words, dedup by word (keep max freq)
        struct HotEntry { std::string py, word; int32_t freq; };
        std::unordered_map<std::string, HotEntry> hotDedup;  // word → best entry

        for (auto& e : all) {
            if (utf8CharCount(e.word) < 2) continue;
            auto it = hotDedup.find(e.word);
            if (it == hotDedup.end() || e.freq > it->second.freq) {
                hotDedup[e.word] = {e.pinyin, e.word, e.freq};
            }
        }

        std::vector<HotEntry> hotEntries;
        hotEntries.reserve(hotDedup.size());
        for (auto& kv : hotDedup) hotEntries.push_back(kv.second);

        // Sort by frequency descending
        std::sort(hotEntries.begin(), hotEntries.end(),
            [](const HotEntry& a, const HotEntry& b) { return a.freq > b.freq; });

        if ((int)hotEntries.size() > hotCount) hotEntries.resize(hotCount);

        // Write hotwords.bin next to dict.bin
        std::string hotPath = op;
        // Replace extension with _hotwords.bin
        size_t slash = hotPath.find_last_of("/\\");
        size_t dot = hotPath.rfind('.');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
            hotPath = hotPath.substr(0, dot);
        }
        hotPath += "_hotwords.bin";

        FILE* hf = fopen(hotPath.c_str(), "wb");
        if (!hf) {
            fprintf(stderr, "  ERROR: cannot create hotwords file\n");
            DeleteFileA(op.c_str());
            DeleteFileA(mixedPath.c_str());
            return 1;
        }
        uint32_t count = (uint32_t)hotEntries.size();
        bool hotWriteOk = fwrite(&count, 4, 1, hf) == 1;
        for (auto& he : hotEntries) {
            uint16_t pyLen = (uint16_t)he.py.size();
            uint16_t wLen  = (uint16_t)he.word.size();
            hotWriteOk = hotWriteOk && fwrite(&pyLen, 2, 1, hf) == 1;
            hotWriteOk = hotWriteOk && fwrite(he.py.data(), 1, pyLen, hf) == pyLen;
            hotWriteOk = hotWriteOk && fwrite(&wLen, 2, 1, hf) == 1;
            hotWriteOk = hotWriteOk && fwrite(he.word.data(), 1, wLen, hf) == wLen;
            hotWriteOk = hotWriteOk && fwrite(&he.freq, 4, 1, hf) == 1;
        }
        if (fflush(hf) != 0) hotWriteOk = false;
        if (fclose(hf) != 0) hotWriteOk = false;
        if (!hotWriteOk) {
            DeleteFileA(hotPath.c_str());
            DeleteFileA(op.c_str());
            DeleteFileA(mixedPath.c_str());
            fprintf(stderr, "  ERROR: cannot write hotwords file\n");
            return 1;
        }
        printf("  Hot words: %u entries → %s (%.2f MB)\n",
               count, hotPath.c_str(), (4.0 + count * 12) / (1024 * 1024));
    }

    printf("Done.\n");
    return 0;
}
