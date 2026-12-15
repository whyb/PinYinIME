// dll/symbols_v_repository.h — Case-sensitive lookup tables for V-mode symbols
// loaded from symbols_v.yaml and symbols_caps_v.yaml under ./cn_dicts.
#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

class SymbolsVRepository {
public:
    void initialize(const std::wstring& dataDirectory);
    void clear();

    const std::vector<std::string>* findFullPinyin(const std::string& key) const;
    const std::vector<std::string>* findDoublePinyin(const std::string& key) const;

    std::size_t fullKeyCount() const { return m_fullPinyin.size(); }
    std::size_t doubleKeyCount() const { return m_doublePinyin.size(); }
    std::size_t fullValueCount() const { return countValues(m_fullPinyin); }
    std::size_t doubleValueCount() const { return countValues(m_doublePinyin); }

private:
    using Table = std::unordered_map<std::string, std::vector<std::string>>;

    static bool loadYaml(const std::wstring& path, Table& table);
    static std::size_t countValues(const Table& table);

    Table m_fullPinyin;
    Table m_doublePinyin;
};
