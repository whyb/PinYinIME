// dll/symbols_v_repository.cpp — Minimal parser for the single-line Rime
// symbol arrays used by V mode.
#include "symbols_v_repository.h"

#include <string_view>
#include <utility>

#include "../shared/runtime_paths.h"
#include "text_resource_io.h"

namespace {

std::string_view trimView(std::string_view value) {
    const std::size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const std::size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string trimCopy(std::string_view value) {
    return std::string(trimView(value));
}

bool parseArrayLine(const std::string& line,
                    std::string& key,
                    std::vector<std::string>& values) {
    const std::string_view trimmed = trimView(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed == "symbols:") {
        return false;
    }
    if (trimmed.front() != '\'') return false;

    std::size_t pos = 1;
    std::string parsedKey;
    bool closedKey = false;
    while (pos < trimmed.size()) {
        const char c = trimmed[pos++];
        if (c == '\'') {
            if (pos < trimmed.size() && trimmed[pos] == '\'') {
                parsedKey.push_back('\'');
                ++pos;
                continue;
            }
            closedKey = true;
            break;
        }
        parsedKey.push_back(c);
    }
    if (!closedKey || parsedKey.empty()) return false;

    while (pos < trimmed.size() && (trimmed[pos] == ' ' || trimmed[pos] == '\t')) ++pos;
    if (pos >= trimmed.size() || trimmed[pos] != ':') return false;
    ++pos;
    while (pos < trimmed.size() && (trimmed[pos] == ' ' || trimmed[pos] == '\t')) ++pos;
    if (pos >= trimmed.size() || trimmed[pos] != '[') return false;
    const std::size_t bodyBegin = ++pos;

    char quote = 0;
    bool escaped = false;
    std::size_t bodyEnd = std::string_view::npos;
    for (std::size_t i = bodyBegin; i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (quote != 0) {
            if (quote == '"' && c == '\\') {
                escaped = true;
            } else if (c == quote) {
                if (quote == '\'' && i + 1 < trimmed.size() && trimmed[i + 1] == '\'') {
                    ++i;
                } else {
                    quote = 0;
                }
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            continue;
        }
        if (c == '#') break;
        if (c == ']') {
            bodyEnd = i;
            break;
        }
    }
    if (bodyEnd == std::string_view::npos) return false;

    const std::string_view body = trimmed.substr(bodyBegin, bodyEnd - bodyBegin);
    std::vector<std::string> parsedValues;
    std::string current;
    quote = 0;
    escaped = false;
    bool hadQuotedToken = false;

    auto flush = [&]() {
        std::string token = trimCopy(current);
        if (!token.empty() || hadQuotedToken) {
            parsedValues.push_back(std::move(token));
        }
        current.clear();
        hadQuotedToken = false;
    };

    for (std::size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (quote == 0) {
            if (c == ',') {
                flush();
                continue;
            }
            if (c == '\'' || c == '"') {
                quote = c;
                hadQuotedToken = true;
                continue;
            }
            current.push_back(c);
            continue;
        }
        if (quote == '\'') {
            if (c == '\'') {
                if (i + 1 < body.size() && body[i + 1] == '\'') {
                    current.push_back('\'');
                    ++i;
                } else {
                    quote = 0;
                }
            } else {
                current.push_back(c);
            }
            continue;
        }
        if (escaped) {
            switch (c) {
            case 'n': current.push_back('\n'); break;
            case 'r': current.push_back('\r'); break;
            case 't': current.push_back('\t'); break;
            default: current.push_back(c); break;
            }
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '"') {
            quote = 0;
        } else {
            current.push_back(c);
        }
    }
    flush();

    key = std::move(parsedKey);
    values = std::move(parsedValues);
    return true;
}

}  // namespace

void SymbolsVRepository::clear() {
    m_fullPinyin.clear();
    m_doublePinyin.clear();
}

void SymbolsVRepository::initialize(const std::wstring& dataDirectory) {
    clear();
    const bool fullLoaded = loadYaml(
        pinyin_paths::JoinPath(dataDirectory, L"symbols_v.yaml"),
        m_fullPinyin);
    const bool doubleLoaded = loadYaml(
        pinyin_paths::JoinPath(dataDirectory, L"symbols_caps_v.yaml"),
        m_doublePinyin);
    if (!fullLoaded || !doubleLoaded) {
        OutputDebugStringA("[PinyinIME] V-mode symbol dictionaries are unavailable\n");
    }
}

bool SymbolsVRepository::loadYaml(const std::wstring& path, Table& table) {
    std::string content;
    if (!pinyin_text_io::readUtf8File(path, content)) return false;
    pinyin_text_io::stripUtf8Bom(content);

    for (const std::string& line : pinyin_text_io::splitLines(content)) {
        std::string key;
        std::vector<std::string> values;
        if (!parseArrayLine(line, key, values)) continue;
        table[std::move(key)] = std::move(values);
    }
    return true;
}

std::size_t SymbolsVRepository::countValues(const Table& table) {
    std::size_t total = 0;
    for (const auto& entry : table) total += entry.second.size();
    return total;
}

const std::vector<std::string>* SymbolsVRepository::findFullPinyin(
    const std::string& key) const {
    const auto it = m_fullPinyin.find(key);
    return it == m_fullPinyin.end() ? nullptr : &it->second;
}

const std::vector<std::string>* SymbolsVRepository::findDoublePinyin(
    const std::string& key) const {
    const auto it = m_doublePinyin.find(key);
    return it == m_doublePinyin.end() ? nullptr : &it->second;
}
