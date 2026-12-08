// shared/pinyin_syllables.h — Full-pinyin syllable validation and segmentation
#pragma once

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <vector>

namespace pinyin_syllables {

// The canonical syllable set used by the existing dictionary pipeline.
// Keep this array sorted; lookups use binary search.
inline constexpr std::string_view kSyllables[] = {
    "a", "ai", "an", "ang", "ao",
    "ba", "bai", "ban", "bang", "bao", "bei", "ben", "beng", "bi",
    "bian", "biao", "bie", "bin", "bing", "bo", "bu",
    "ca", "cai", "can", "cang", "cao", "ce", "cen", "ceng", "cha",
    "chai", "chan", "chang", "chao", "che", "chen", "cheng", "chi",
    "chong", "chou", "chu", "chuai", "chuan", "chuang", "chui", "chun",
    "chuo", "ci", "cong", "cou", "cu", "cuan", "cui", "cun", "cuo",
    "da", "dai", "dan", "dang", "dao", "de", "dei", "den", "deng", "di",
    "dian", "diao", "die", "ding", "diu", "dong", "dou", "du", "duan",
    "dui", "dun", "duo",
    "e", "ei", "en", "eng", "er",
    "fa", "fan", "fang", "fei", "fen", "feng", "fo", "fou", "fu",
    "ga", "gai", "gan", "gang", "gao", "ge", "gei", "gen", "geng",
    "gong", "gou", "gu", "gua", "guai", "guan", "guang", "gui", "gun",
    "guo",
    "ha", "hai", "han", "hang", "hao", "he", "hei", "hen", "heng",
    "hong", "hou", "hu", "hua", "huai", "huan", "huang", "hui", "hun",
    "huo",
    "ji", "jia", "jian", "jiang", "jiao", "jie", "jin", "jing", "jiong",
    "jiu", "ju", "juan", "jue", "jun",
    "ka", "kai", "kan", "kang", "kao", "ke", "kei", "ken", "keng",
    "kong", "kou", "ku", "kua", "kuai", "kuan", "kuang", "kui", "kun",
    "kuo",
    "la", "lai", "lan", "lang", "lao", "le", "lei", "leng", "li", "lia",
    "lian", "liang", "liao", "lie", "lin", "ling", "liu", "long", "lou",
    "lu", "luan", "lun", "luo", "lv", "lve",
    "ma", "mai", "man", "mang", "mao", "me", "mei", "men", "meng", "mi",
    "mian", "miao", "mie", "min", "ming", "miu", "mo", "mou", "mu",
    "na", "nai", "nan", "nang", "nao", "ne", "nei", "nen", "neng", "ni",
    "nian", "niang", "niao", "nie", "nin", "ning", "niu", "nong", "nou",
    "nu", "nuan", "nuo", "nv", "nve",
    "o", "ou",
    "pa", "pai", "pan", "pang", "pao", "pei", "pen", "peng", "pi",
    "pian", "piao", "pie", "pin", "ping", "po", "pou", "pu",
    "qi", "qia", "qian", "qiang", "qiao", "qie", "qin", "qing", "qiong",
    "qiu", "qu", "quan", "que", "qun",
    "ran", "rang", "rao", "re", "ren", "reng", "ri", "rong", "rou",
    "ru", "ruan", "rui", "run", "ruo",
    "sa", "sai", "san", "sang", "sao", "se", "sen", "seng", "sha",
    "shai", "shan", "shang", "shao", "she", "shei", "shen", "sheng",
    "shi", "shou", "shu", "shua", "shuai", "shuan", "shuang", "shui",
    "shun", "shuo", "si", "song", "sou", "su", "suan", "sui", "sun",
    "suo",
    "ta", "tai", "tan", "tang", "tao", "te", "tei", "teng", "ti", "tian",
    "tiao", "tie", "ting", "tong", "tou", "tu", "tuan", "tui", "tun",
    "tuo",
    "wa", "wai", "wan", "wang", "wei", "wen", "weng", "wo", "wu",
    "xi", "xia", "xian", "xiang", "xiao", "xie", "xin", "xing", "xiong",
    "xiu", "xu", "xuan", "xue", "xun",
    "ya", "yan", "yang", "yao", "ye", "yi", "yin", "ying", "yo", "yong",
    "you", "yu", "yuan", "yue", "yun",
    "za", "zai", "zan", "zang", "zao", "ze", "zei", "zen", "zeng",
    "zha", "zhai", "zhan", "zhang", "zhao", "zhe", "zhei", "zhen",
    "zheng", "zhi", "zhong", "zhou", "zhu", "zhua", "zhuai", "zhuan",
    "zhuang", "zhui", "zhun", "zhuo", "zi", "zong", "zou", "zu", "zuan",
    "zui", "zun", "zuo",
};

inline constexpr std::size_t kMaxSyllableLength = 6;

inline bool IsSyllable(std::string_view value) {
    return std::binary_search(std::begin(kSyllables), std::end(kSyllables), value);
}

inline bool IsSyllablePrefix(std::string_view value) {
    if (value.empty()) {
        return true;
    }
    const auto it = std::lower_bound(
        std::begin(kSyllables),
        std::end(kSyllables),
        value);
    return it != std::end(kSyllables) &&
           it->size() >= value.size() &&
           it->compare(0, value.size(), value) == 0;
}

struct SyllableSegment {
    std::size_t begin = 0;
    std::size_t end = 0;
    bool complete = false;
};

namespace detail {

inline bool FindCompleteSegmentation(
    std::string_view raw,
    std::size_t position,
    std::vector<std::size_t>& ends) {
    if (position == raw.size()) {
        return true;
    }

    const std::size_t remaining = raw.size() - position;
    const std::size_t maxLength = std::min(kMaxSyllableLength, remaining);
    for (std::size_t length = maxLength; length > 0; --length) {
        if (!IsSyllable(raw.substr(position, length))) {
            continue;
        }
        ends.push_back(position + length);
        if (FindCompleteSegmentation(raw, position + length, ends)) {
            return true;
        }
        ends.pop_back();
    }
    return false;
}

inline bool FindSegmentationWithPartialTail(
    std::string_view raw,
    std::size_t position,
    std::vector<std::size_t>& ends,
    std::vector<bool>& completeness) {
    if (position == raw.size()) {
        return true;
    }

    const std::string_view suffix = raw.substr(position);

    // Prefer the longest recognizable unfinished tail over splitting it into
    // unrelated complete syllables. For example, incremental "tia" remains
    // the unfinished tail of "tian" instead of becoming "ti" + "a".
    if (!IsSyllable(suffix) && IsSyllablePrefix(suffix)) {
        ends.push_back(raw.size());
        completeness.push_back(false);
        return true;
    }

    const std::size_t maxLength = std::min(kMaxSyllableLength, suffix.size());
    for (std::size_t length = maxLength; length > 0; --length) {
        if (!IsSyllable(suffix.substr(0, length))) {
            continue;
        }
        ends.push_back(position + length);
        completeness.push_back(true);
        if (FindSegmentationWithPartialTail(raw, position + length, ends, completeness)) {
            return true;
        }
        completeness.pop_back();
        ends.pop_back();
    }
    return false;
}
} // namespace detail

// Produces deterministic full-pinyin segments without consulting a dictionary
// or ranking language-model candidates. Complete syllables are preferred,
// longest first at each position. A recognizable unfinished suffix is kept as\n// one tail segment so incremental input remains visible.
inline std::vector<SyllableSegment> Segment(std::string_view raw) {
    if (raw.empty()) {
        return {};
    }

    std::vector<std::size_t> ends;
    std::vector<bool> completeness;
    if (!detail::FindSegmentationWithPartialTail(raw, 0, ends, completeness)) {
        ends.push_back(raw.size());
        completeness.push_back(false);
    }

    std::vector<SyllableSegment> result;
    result.reserve(ends.size());
    std::size_t begin = 0;
    for (std::size_t i = 0; i < ends.size(); ++i) {
        result.push_back({begin, ends[i], completeness[i]});
        begin = ends[i];
    }
    return result;
}

} // namespace pinyin_syllables
