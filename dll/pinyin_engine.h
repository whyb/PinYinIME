// dll/pinyin_engine.h — PinyinEngine (从 main.cpp 提取, 适配 DLL)
// 核心拼音搜索引擎: 字典查询 + DP分词 + 自学习
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <fstream>
#include <algorithm>
#include "dict_client.h"
#include "../shared/pinyin_settings.h"
#include "../shared/double_pinyin.h"
#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"
#include "s2t_data.h"

extern HINSTANCE g_hDllInst;

class PinyinEngine {
public:
    using UserDict = std::unordered_map<std::string,
        std::vector<std::pair<std::string, int>>>;

    DictClient m_dict;
    UserDict m_userDict;
    UserDict m_userDictPersisted;
    // Raw user keystrokes. In double-pinyin mode this remains the scheme code.
    std::string m_buffer;
    // Canonical full-pinyin key used for dictionary lookup and learning.
    std::string m_lookupKey;
    std::vector<std::pair<std::string,int>> m_candidates;
    int m_pageIndex = 0;
    bool m_userDictDirty = false;
    static constexpr int USER_WEIGHT_INITIAL = 1000;
    static constexpr int USER_WEIGHT_INCREMENT = 1000;
    static constexpr int USER_WEIGHT_MAX = 100000;
    static constexpr int USER_WEIGHT_LEGACY_MAX = 4000;
    static constexpr int USER_WEIGHT_DECAY_DIVISOR = 4;
    PinyinSettings* m_pSettings = nullptr;
    // Per-keystroke cache: avoids redundant IPC queries for same syllable
    std::unordered_map<std::string, std::vector<DictClient::Entry>> m_sylCache;

    void setSettings(PinyinSettings* p) { m_pSettings = p; }

    int getPageSize() const {
        if (m_pSettings) {
            int cnt = m_pSettings->candidateCount;
            return (cnt >= 3 && cnt <= 9) ? cnt : 5;
        }
        return 5;
    }

    void init() {
        m_dict.init();
        loadUserDict();
    }

    bool reloadSettings() {
        if (!m_pSettings) return false;
        PinyinSettings loaded;
        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::string path = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinSettingsPathW());
        if (!loaded.loadFromFile(path)) return false;
        *m_pSettings = loaded;
        clear();
        return true;
    }

    void shutdown() {
        m_dict.shutdown();
    }

    static bool readUserDictFile(const std::string& path, UserDict& out) {
        out.clear();
        std::ifstream fin(path);
        if (!fin.is_open()) return false;

        bool v2Format = false;
        int loaded = 0;
        std::string line;
        while (std::getline(fin, line)) {
            if (line.empty()) continue;
            if (line[0] == '#') {
                if (line.find("user dictionary v2") != std::string::npos)
                    v2Format = true;
                continue;
            }

            const size_t t1 = line.find('\t');
            const size_t t2 = line.find('\t', t1 + 1);
            if (t1 == std::string::npos || t2 == std::string::npos) continue;
            const std::string key = line.substr(0, t1);
            const std::string word = line.substr(t1 + 1, t2 - t1 - 1);
            int weight = 0;
            try { weight = std::stoi(line.substr(t2 + 1)); } catch (...) { continue; }
            if (key.empty() || word.empty() || weight <= 0) continue;

            const int cap = v2Format ? USER_WEIGHT_MAX : USER_WEIGHT_LEGACY_MAX;
            weight = std::clamp(weight, 1, cap);
            auto& entries = out[key];
            auto existing = std::find_if(entries.begin(), entries.end(),
                [&word](const auto& e) { return e.first == word; });
            if (existing == entries.end()) entries.push_back({word, weight});
            else existing->second = (std::max)(existing->second, weight);
            ++loaded;
        }
        return loaded > 0;
    }

    void loadUserDict() {
        // A failed deferred save must not be discarded when TSF reactivates
        // the same engine instance.
        if (m_userDictDirty) return;

        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::wstring runtimeDir = pinyin_paths::GetPinyinDataDirectoryW();
        const std::string userDictPath = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinUserDictPathW());
        const std::string tempDictPath = pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.tmp"));
        UserDict loaded;
        if (!readUserDictFile(userDictPath, loaded)) {
            readUserDictFile(tempDictPath, loaded);
        }
        m_userDict = std::move(loaded);
        normalizeUserDict();
        m_userDictPersisted = m_userDict;
        m_userDictDirty = false;
    }

    static void addUserWeightDelta(UserDict& dict, const std::string& key,
                                   const std::string& word, int delta) {
        if (key.empty() || word.empty() || delta == 0) return;
        auto& entries = dict[key];
        auto existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        const int oldWeight = existing == entries.end() ? 0 : existing->second;
        const int newWeight = std::clamp(oldWeight + delta, 0, USER_WEIGHT_MAX);
        if (newWeight <= 0) {
            if (existing != entries.end()) entries.erase(existing);
            if (entries.empty()) dict.erase(key);
            return;
        }
        if (existing == entries.end()) entries.push_back({word, newWeight});
        else existing->second = newWeight;
    }

    static void normalizeUserEntries(std::vector<std::pair<std::string, int>>& entries) {
        std::unordered_map<std::string, int> merged;
        merged.reserve(entries.size());
        for (const auto& entry : entries) {
            if (entry.first.empty() || entry.second <= 0) continue;
            int& weight = merged[entry.first];
            weight = (std::max)(weight, std::min(entry.second, USER_WEIGHT_MAX));
        }
        entries.clear();
        entries.reserve(merged.size());
        for (const auto& entry : merged) entries.push_back(entry);
        std::sort(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) {
                if (a.second != b.second) return a.second > b.second;
                return a.first < b.first;
            });
    }

    static void normalizeUserMap(UserDict& dict) {
        for (auto it = dict.begin(); it != dict.end(); ) {
            normalizeUserEntries(it->second);
            if (it->second.empty()) it = dict.erase(it);
            else ++it;
        }
    }

    void normalizeUserDict() {
        normalizeUserMap(m_userDict);
    }

    void saveUserDict() {
        if (!m_userDictDirty) return;
        pinyin_paths::EnsurePinyinDataDirectoriesW();
        const std::wstring runtimeDir = pinyin_paths::GetPinyinDataDirectoryW();
        const std::string mainPath = pinyin_paths::Utf8FromWide(pinyin_paths::GetPinyinUserDictPathW());
        const std::string tempPath = pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.")) +
            std::to_string(GetCurrentProcessId()) + "." +
            std::to_string(GetCurrentThreadId()) + ".tmp";

        // All injected TSF processes and all interactive sessions share this
        // ProgramData file. An exclusive lock file serializes the whole
        // read-merge-write transaction without relying on session-local names.
        const std::wstring lockPath = pinyin_paths::JoinPath(runtimeDir, L"user.dict.lock");
        HANDLE saveLock = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 40 && saveLock == INVALID_HANDLE_VALUE; ++attempt) {
            saveLock = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (saveLock == INVALID_HANDLE_VALUE) Sleep(50);
        }
        if (saveLock == INVALID_HANDLE_VALUE) return;

        UserDict merged;
        if (!readUserDictFile(mainPath, merged)) {
            readUserDictFile(pinyin_paths::Utf8FromWide(pinyin_paths::JoinPath(runtimeDir, L"user.dict.tmp")), merged);
        }

        // Apply this process's net changes to the latest on-disk state. This
        // preserves learning from other app processes while allowing decays
        // and repeated selections to remain additive instead of being reset
        // by a whole-file max() merge.
        for (const auto& kv : m_userDict) {
            for (const auto& entry : kv.second) {
                const auto baseIt = m_userDictPersisted.find(kv.first);
                int baseWeight = 0;
                if (baseIt != m_userDictPersisted.end()) {
                    const auto& baseEntries = baseIt->second;
                    auto found = std::find_if(baseEntries.begin(), baseEntries.end(),
                        [&entry](const auto& base) { return base.first == entry.first; });
                    if (found != baseEntries.end()) baseWeight = found->second;
                }
                addUserWeightDelta(merged, kv.first, entry.first,
                                   entry.second - baseWeight);
            }
        }
        for (const auto& kv : m_userDictPersisted) {
            const auto currentIt = m_userDict.find(kv.first);
            for (const auto& base : kv.second) {
                bool stillPresent = false;
                if (currentIt != m_userDict.end()) {
                    stillPresent = std::any_of(currentIt->second.begin(), currentIt->second.end(),
                        [&base](const auto& current) { return current.first == base.first; });
                }
                if (!stillPresent) addUserWeightDelta(merged, kv.first, base.first, -base.second);
            }
        }

        normalizeUserMap(merged);

        bool writeOk = false;
        {
            std::ofstream fout(tempPath, std::ios::trunc);
            if (fout.is_open()) {
                fout << "# PinyinIME user dictionary v2 - pinyin\tword\tweight\n";
                std::vector<std::string> keys;
                keys.reserve(merged.size());
                for (const auto& kv : merged) keys.push_back(kv.first);
                std::sort(keys.begin(), keys.end());
                for (const auto& key : keys) {
                    const auto it = merged.find(key);
                    if (it == merged.end()) continue;
                    for (const auto& entry : it->second) {
                        fout << key << "\t" << entry.first << "\t"
                             << entry.second << "\n";
                    }
                }
                writeOk = fout.good();
            }
        }

        if (writeOk) {
            writeOk = MoveFileExA(tempPath.c_str(), mainPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        }
        if (!writeOk) {
            DeleteFileA(tempPath.c_str());
        } else {
            m_userDict = merged;
            m_userDictPersisted = merged;
            m_userDictDirty = false;
        }

        CloseHandle(saveLock);
    }

    void reinforceUserCandidate(const std::string& key, const std::string& word) {
        if (key.empty() || word.empty()) return;
        auto& entries = m_userDict[key];

        auto existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        // Recent alternatives fade, but the selected word itself accumulates
        // weight across repeated selections.
        for (auto& entry : entries) {
            if (existing == entries.end() || entry.first != word)
                entry.second /= USER_WEIGHT_DECAY_DIVISOR;
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(),
            [](const auto& entry) { return entry.second <= 0; }), entries.end());

        existing = std::find_if(entries.begin(), entries.end(),
            [&word](const auto& entry) { return entry.first == word; });
        if (existing == entries.end()) {
            entries.push_back({word, USER_WEIGHT_INITIAL});
        } else {
            existing->second = std::min(USER_WEIGHT_MAX,
                existing->second + USER_WEIGHT_INCREMENT);
        }
        normalizeUserEntries(entries);
        m_userDictDirty = true;
    }
    void clear() {
        m_buffer.clear();
        m_lookupKey.clear();
        m_candidates.clear();
        m_pageIndex = 0;
    }

    std::string displayBuffer() const {
        if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
            // Double-pinyin composition shows the raw scheme code the user typed.
            // m_lookupKey remains the canonical full-pinyin key for dictionary
            // lookup and learning.
            return m_buffer;
        }
        return !m_lookupKey.empty() ? m_lookupKey : m_buffer;
    }

    void addChar(char c) {
        m_buffer += c;
        updateCandidates();
    }

    void backspace() {
        if (m_buffer.empty()) return;
        m_buffer.pop_back();
        if (m_buffer.empty()) {
            m_lookupKey.clear();
            m_candidates.clear();
            m_pageIndex = 0;
        }
        else updateCandidates();
    }

    std::vector<std::pair<std::string,int>> getTopCandidates(const std::string& syl, int n) {
        m_dict.trySwapBackground();
        std::vector<std::pair<std::string,int>> result;
        std::unordered_set<std::string> seen;

        // Learned entries are stored separately from dictionary frequencies and
        // deliberately lead the list. This makes a recent user choice affect
        // both segmentation and the final candidate order.
        auto uit = m_userDict.find(syl);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                if (seen.insert(entry.first).second) result.push_back(entry);
            }
        }

        auto cacheIt = m_sylCache.find(syl);
        if (cacheIt != m_sylCache.end()) {
            for (const auto& entry : cacheIt->second) {
                if (seen.insert(entry.word).second) result.push_back({entry.word, entry.freq});
            }
        } else {
            auto entries = m_dict.find(syl);
            m_sylCache[syl] = entries;
            for (const auto& entry : entries) {
                if (seen.insert(entry.word).second) result.push_back({entry.word, entry.freq});
            }
        }

        if (n > 0 && static_cast<int>(result.size()) > n) result.resize(n);
        return result;
    }
    static const std::unordered_set<std::string>& validSyllables() {
        static std::unordered_set<std::string> s;
        if (s.empty()) {
            const char* raw[] = {
                "a","ai","an","ang","ao","ba","bai","ban","bang","bao","bei","ben","beng","bi","bian","biao","bie","bin","bing","bo","bu",
                "ca","cai","can","cang","cao","ce","cen","ceng","cha","chai","chan","chang","chao","che","chen",
                "cheng","chi","chong","chou","chu","chuai","chuan","chuang","chui","chun","chuo","ci","cong","cou","cu","cuan","cui","cun","cuo",
                "da","dai","dan","dang","dao","de","dei","den","deng","di","dian","diao","die","ding","diu","dong","dou","du","duan","dui","dun","duo",
                "e","ei","en","eng","er","fa","fan","fang","fei","fen","feng","fo","fou","fu",
                "ga","gai","gan","gang","gao","ge","gei","gen","geng","gong","gou","gu","gua","guai","guan","guang","gui","gun","guo",
                "ha","hai","han","hang","hao","he","hei","hen","heng","hong","hou","hu","hua","huai","huan","huang","hui","hun","huo",
                "ji","jia","jian","jiang","jiao","jie","jin","jing","jiong","jiu","ju","juan","jue","jun",
                "ka","kai","kan","kang","kao","ke","kei","ken","keng","kong","kou","ku","kua","kuai","kuan","kuang","kui","kun","kuo",
                "la","lai","lan","lang","lao","le","lei","leng","li","lia","lian","liang","liao","lie","lin","ling","liu","long","lou","lu","luan","lun","luo","lv","lve",
                "ma","mai","man","mang","mao","me","mei","men","meng","mi","mian","miao","mie","min","ming","miu","mo","mou","mu",
                "na","nai","nan","nang","nao","ne","nei","nen","neng","ni","nian","niang","niao","nie","nin","ning","niu","nong","nou","nu","nuan","nuo","nv","nve",
                "o","ou","pa","pai","pan","pang","pao","pei","pen","peng","pi","pian","piao","pie","pin","ping","po","pou","pu",
                "qi","qia","qian","qiang","qiao","qie","qin","qing","qiong","qiu","qu","quan","que","qun",
                "ran","rang","rao","re","ren","reng","ri","rong","rou","ru","ruan","rui","run","ruo",
                "sa","sai","san","sang","sao","se","sen","seng","sha","shai","shan","shang","shao","she","shei","shen","sheng","shi","shou","shu","shua","shuai","shuan","shuang","shui","shun","shuo",
                "si","song","sou","su","suan","sui","sun","suo",
                "ta","tai","tan","tang","tao","te","tei","teng","ti","tian","tiao","tie","ting","tong","tou","tu","tuan","tui","tun","tuo",
                "wa","wai","wan","wang","wei","wen","weng","wo","wu",
                "xi","xia","xian","xiang","xiao","xie","xin","xing","xiong","xiu","xu","xuan","xue","xun",
                "ya","yan","yang","yao","ye","yi","yin","ying","yo","yong","you","yu","yuan","yue","yun",
                "za","zai","zan","zang","zao","ze","zei","zen","zeng","zha","zhai","zhan","zhang","zhao","zhe","zhei","zhen","zheng","zhi","zhong","zhou","zhu","zhua","zhuai","zhuan","zhuang","zhui","zhun","zhuo",
                "zi","zong","zou","zu","zuan","zui","zun","zuo"
            };
            for (int i = 0; i < sizeof(raw)/sizeof(raw[0]); i++) s.insert(raw[i]);
        }
        return s;
    }

    struct Segmentation {
        std::vector<std::string> sylls;
        int totalFreq = 0, minFreq = 0, count = 0;
    };

    std::vector<Segmentation> segmentPinyin(const std::string& buf) {
        int n = (int)buf.size();
        const auto& vs = validSyllables();
        std::vector<std::vector<Segmentation>> dp(n + 1);
        dp[0].push_back({{}, 0, 99999, 0});
        for (int i = 0; i < n; i++) {
            if (dp[i].empty()) continue;
            for (int len = 1; len <= 6 && i + len <= n; len++) {
                std::string syl = buf.substr(i, len);
                if (!vs.count(syl)) continue;
                int topFreq = 0;
                auto cands = getTopCandidates(syl, 1);
                topFreq = (!cands.empty()) ? cands[0].second : 1;
                for (auto& seg : dp[i]) {
                    Segmentation ns = seg;
                    ns.sylls.push_back(syl);
                    ns.totalFreq += topFreq;
                    ns.minFreq = (std::min)(seg.minFreq, topFreq);
                    ns.count = seg.count + 1;
                    dp[i + len].push_back(ns);
                }
            }
            if (dp[i].size() > 20) {
                std::sort(dp[i].begin(), dp[i].end(), [](const Segmentation& a, const Segmentation& b) {
                    // Primary: total frequency (prefer commonly-used syllables overall)
                    if (a.totalFreq != b.totalFreq) return a.totalFreq > b.totalFreq;
                    // Secondary: worst syllable frequency (break ties)
                    if (a.minFreq != b.minFreq) return a.minFreq > b.minFreq;
                    return a.count < b.count;
                });
                dp[i].resize(20);
            }
        }
        auto& full = dp[n];
        std::sort(full.begin(), full.end(), [](const Segmentation& a, const Segmentation& b) {
            if (a.totalFreq != b.totalFreq) return a.totalFreq > b.totalFreq;
            if (a.minFreq != b.minFreq) return a.minFreq > b.minFreq;
            return a.count < b.count;
        });
        if (full.size() > 24) full.resize(24);
        return full;
    }

    std::vector<std::pair<std::string,int>> genCombinedCandidates(const std::vector<Segmentation>& segs) {
        std::vector<std::pair<std::string,int>> result;
        std::unordered_set<std::string> seen;
        for (auto& seg : segs) {
            if (seg.sylls.empty()) continue;
            std::vector<std::vector<std::pair<std::string,int>>> perSyl;
            for (auto& syl : seg.sylls) {
                auto cands = getTopCandidates(syl, 5);
                if (cands.empty()) cands.push_back({syl, 1});
                perSyl.push_back(cands);
            }
            {   // Top-1 for each syllable
                std::string combined; int sumFreq = 0;
                for (size_t k = 0; k < perSyl.size(); k++) { combined += perSyl[k][0].first; sumFreq += perSyl[k][0].second; }
                // Use totalFreq directly — don't divide by count (penalizes longer correct results)
                if (seen.insert(combined).second) result.push_back({combined, sumFreq});
            }
            for (size_t v = 0; v < perSyl.size() && result.size() < 60; v++) {
                for (int ci = 1; ci < (int)perSyl[v].size() && ci <= 3; ci++) {
                    std::string combined; int sumFreq = 0;
                    for (size_t k = 0; k < perSyl.size(); k++) { int pick = (k == v) ? ci : 0; combined += perSyl[k][pick].first; sumFreq += perSyl[k][pick].second; }
                    if (seen.insert(combined).second) result.push_back({combined, sumFreq});
                }
            }
            // Two-syllable variants: try alternative for TWO syllables at once
            // characters need non-top-1 candidates to form the desired word.
            for (size_t v1 = 0; v1 < perSyl.size(); v1++) {
                for (size_t v2 = v1 + 1; v2 < perSyl.size(); v2++) {
                    for (int c1 = 1; c1 < (int)perSyl[v1].size() && c1 <= 3; c1++) {
                        for (int c2 = 1; c2 < (int)perSyl[v2].size() && c2 <= 3; c2++) {
                            std::string combined; int sumFreq = 0;
                            for (size_t k = 0; k < perSyl.size(); k++) {
                                int pick = 0;
                                if (k == v1) pick = c1;
                                else if (k == v2) pick = c2;
                                combined += perSyl[k][pick].first;
                                sumFreq += perSyl[k][pick].second;
                            }
                            if (seen.insert(combined).second) result.push_back({combined, sumFreq});
                        }
                    }
                }
            }
            // Boost: if first 2-3 syllables' concatenated pinyin matches
            // a known dict entry, boost ONLY combinations starting with
            if (seg.sylls.size() >= 2) {
                std::string pyPrefix;
                for (size_t si = 0; si < seg.sylls.size() && si < 3; ++si) {
                    pyPrefix += seg.sylls[si];
                    if (si >= 1) {
                        auto de = m_dict.find(pyPrefix);
                        if (!de.empty() && !de[0].word.empty()) {
                            const std::string& dictWord = de[0].word;
                            int boost = de[0].freq;
                            for (auto& c : result) {
                                if (c.first.compare(0, dictWord.size(), dictWord) == 0) {
                                    c.second += boost;
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b){ return a.second > b.second; });
        if (result.size() > 50) result.resize(50);
        return result;
    }

    // Generate fuzzy pinyin variants for a lookup key.
    // Returns at most one variant per enabled fuzzy group (max 7).
    std::vector<std::string> getFuzzyVariants(const std::string& key) {
        std::vector<std::string> variants;
        if (!m_pSettings) return variants;

        struct Rule { bool enabled; std::string from, to; };
        Rule rules[] = {
            {m_pSettings->fuzzyZ_Zh,  "zh", "z"},
            {m_pSettings->fuzzyZ_Zh,  "z",  "zh"},
            {m_pSettings->fuzzyC_Ch,  "ch", "c"},
            {m_pSettings->fuzzyC_Ch,  "c",  "ch"},
            {m_pSettings->fuzzyS_Sh,  "sh", "s"},
            {m_pSettings->fuzzyS_Sh,  "s",  "sh"},
            {m_pSettings->fuzzyN_L,   "n",  "l"},
            {m_pSettings->fuzzyF_H,   "f",  "h"},
            {m_pSettings->fuzzyEn_Eng,"en", "eng"},
            {m_pSettings->fuzzyIn_Ing,"in", "ing"},
        };

        for (auto& r : rules) {
            if (!r.enabled) continue;
            size_t pos = key.find(r.from);
            // For consonant pairs (n/l, f/h, z/zh, etc.), only match at syllable-start.
            // Syllable-start = position 0 or after a vowel.
            while (pos != std::string::npos) {
                bool isInitial = (pos == 0 ||
                    key[pos-1] == 'a' || key[pos-1] == 'e' || key[pos-1] == 'i' ||
                    key[pos-1] == 'o' || key[pos-1] == 'u' || key[pos-1] == 'v');
                // For eng/en and ing/in, match anywhere (they are finals)
                bool isFinal = (r.from == "en" || r.from == "eng" ||
                                r.from == "in" || r.from == "ing");
                if (isInitial || isFinal) {
                    std::string v = key;
                    v.replace(pos, r.from.size(), r.to);
                    if (v != key) variants.push_back(v);
                    break;  // One variant per rule
                }
                pos = key.find(r.from, pos + 1);
            }
        }
        // Deduplicate
        std::sort(variants.begin(), variants.end());
        variants.erase(std::unique(variants.begin(), variants.end()), variants.end());
        return variants;
    }

    void updateCandidates() {
        m_dict.trySwapBackground();  // 检查后台词库是否加载完成
        m_candidates.clear();
        m_sylCache.clear();  // Reset per-keystroke syllable cache
        m_pageIndex = 0;
        if (m_buffer.empty()) {
            m_lookupKey.clear();
            return;
        }

        m_lookupKey.clear();
        if (m_pSettings && m_pSettings->inputMode == InputMode::DoublePinyin) {
            // Double-pinyin mode is strict: never fall back to treating the
            // raw scheme code as full pinyin.
            if (!DoublePinyin::TryDecodeBest(
                    m_buffer, m_pSettings->doublePinyinScheme, m_lookupKey)) {
                return;
            }
        } else {
            m_lookupKey = DoublePinyin::NormalizeFullPinyin(m_buffer);
        }
        if (m_lookupKey.empty()) return;
        const std::string& lookup = m_lookupKey;

        // The IPC service returns results in exact-first-then-prefix order
        // (BinaryDictReader::query). We preserve that order — don't re-sort
        // by frequency or prefix results with higher freq would overtake
        // exact matches (e.g. "年" from "nian" before "你" for "ni").
        std::unordered_set<std::string> seen;
        std::vector<std::pair<std::string,int>> dictVec;

        // 1. Learned choices for this exact pinyin key lead the page. Their
        // weight is independent from dictionary frequency, so it cannot be
        // drowned out by a large system-dictionary score.
        auto uit = m_userDict.find(lookup);
        if (uit != m_userDict.end()) {
            for (const auto& entry : uit->second) {
                if (seen.insert(entry.first).second)
                    dictVec.push_back({entry.first, entry.second});
            }
        }

        // 2. Exact + prefix dictionary lookup. Already-learned words are
        // skipped here but remain represented by the higher-priority entry
        // above, so learning an existing dictionary word now actually works.
        auto entries = m_dict.find(lookup);
        for (const auto& entry : entries) {
            if (seen.insert(entry.word).second)
                dictVec.push_back({entry.word, entry.freq});
        }

        // 3. Fuzzy pinyin variants — penalized, appended at end
        auto fuzzyVariants = getFuzzyVariants(lookup);
        for (auto& fv : fuzzyVariants) {
            auto fe = m_dict.find(fv);
            for (auto& p : fe) {
                if (seen.insert(p.word).second)
                    dictVec.push_back({p.word, (std::max)(1, p.freq / 3)});
            }
        }

        // 4. Sentence composition for long or otherwise unproductive queries.
        // Compose scores are internal ordering hints, not real dictionary
        // frequencies, so they must not replace normal candidate frequencies.
        if (lookup.size() >= 8 || dictVec.empty()) {
            auto composed = m_dict.compose(lookup);
            std::stable_sort(composed.begin(), composed.end(),
                [](const auto& a, const auto& b) { return a.freq > b.freq; });
            for (auto& p : composed) {
                if (seen.insert(p.word).second)
                    dictVec.push_back({p.word, 1});
            }
        }

        // 5. DP segmentation combinations (appended after all dict results)
        std::vector<std::pair<std::string,int>> dpVec;
        if (lookup.size() >= 3) {
            auto segs = segmentPinyin(lookup);
            if (!segs.empty()) {
                auto combined = genCombinedCandidates(segs);
                for (auto& c : combined) {
                    if (seen.insert(c.first).second)
                        dpVec.push_back(c);
                }
            }
        }
        m_candidates = dictVec;
        m_candidates.insert(m_candidates.end(), dpVec.begin(), dpVec.end());
    }

    std::vector<std::pair<std::string,int>> getPageCandidates() {
        std::vector<std::pair<std::string,int>> result;
        int ps = getPageSize(), start = m_pageIndex * ps;
        for (int i = start; i < start + ps && i < (int)m_candidates.size(); i++) result.push_back(m_candidates[i]);
        return result;
    }

    void nextPage() {
        int ps = getPageSize(), maxPage = ((int)m_candidates.size() + ps - 1) / ps - 1;
        if (maxPage < 0) maxPage = 0;
        if (m_pageIndex < maxPage) m_pageIndex++;
    }

    void prevPage() {
        if (m_pageIndex > 0) m_pageIndex--;
    }

    std::string selectCandidate(int index) {
        int globalIdx = m_pageIndex * getPageSize() + index;
        if (globalIdx < 0 || globalIdx >= (int)m_candidates.size()) return "";
        auto& selected = m_candidates[globalIdx];
        std::string lowerKey = m_lookupKey;
        if (lowerKey.empty()) lowerKey = DoublePinyin::NormalizeFullPinyin(m_buffer);

        // Learning is memory-only here. Persistence is deferred to TSF
        // Deactivate, so candidate commits never perform disk I/O.
        reinforceUserCandidate(lowerKey, selected.first);

        std::string result = selected.first;
        if (m_pSettings && m_pSettings->useTraditional) {
            result = wideToUtf8(toTraditional(utf8ToWide(result)));
        }
        clear();
        return result;
    }
};
