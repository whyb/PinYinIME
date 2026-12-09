// dll/opencc_converter.cpp — OpenCC converters are created once per DLL process.
#include "opencc_converter.h"

#include "opencc/src/SimpleConverter.hpp"

#include <exception>
#include <vector>

#include "../shared/utf_utils.h"
#include "../shared/runtime_paths.h"

namespace {
std::string ConfigName(ChineseConversion mode) {
    switch (mode) {
    case ChineseConversion::OpenCCStandard: return "s2t.json";
    case ChineseConversion::Taiwan: return "s2tw.json";
    case ChineseConversion::HongKong: return "s2hk.json";
    case ChineseConversion::TaiwanPhrases: return "s2twp.json";
    default: return {};
    }
}
} // namespace

OpenCCConverter::~OpenCCConverter() {
    clear();
}

void OpenCCConverter::initialize(const std::wstring& openccDirectory) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_directory = openccDirectory;
    m_standard.reset();
    m_taiwan.reset();
    m_hongKong.reset();
    m_taiwanPhrases.reset();
}

void OpenCCConverter::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_standard.reset();
    m_taiwan.reset();
    m_hongKong.reset();
    m_taiwanPhrases.reset();
}

std::unique_ptr<opencc::SimpleConverter>* OpenCCConverter::slotFor(ChineseConversion mode) {
    switch (mode) {
    case ChineseConversion::OpenCCStandard: return &m_standard;
    case ChineseConversion::Taiwan: return &m_taiwan;
    case ChineseConversion::HongKong: return &m_hongKong;
    case ChineseConversion::TaiwanPhrases: return &m_taiwanPhrases;
    default: return nullptr;
    }
}

opencc::SimpleConverter* OpenCCConverter::converterFor(ChineseConversion mode) {
    auto* slot = slotFor(mode);
    if (!slot) return nullptr;
    if (!*slot) {
        try {
            const std::string config = ConfigName(mode);
            const std::string directory = pinyin_paths::Utf8FromWide(m_directory);
            *slot = std::make_unique<opencc::SimpleConverter>(config, std::vector<std::string>{directory});
        } catch (...) {
            slot->reset();
            OutputDebugStringA("[PinyinIME] OpenCC converter initialization failed\n");
            return nullptr;
        }
    }
    return slot->get();
}

std::string OpenCCConverter::convertUtf8(const std::string& text, ChineseConversion mode) {
    if (mode == ChineseConversion::None || text.empty()) return text;
    std::lock_guard<std::mutex> lock(m_mutex);
    opencc::SimpleConverter* converter = converterFor(mode);
    if (!converter) return text;
    try {
        return converter->Convert(text);
    } catch (...) {
        OutputDebugStringA("[PinyinIME] OpenCC conversion failed\n");
        return text;
    }
}

std::wstring OpenCCConverter::convertWide(const std::wstring& text, ChineseConversion mode) {
    return utf8ToWide(convertUtf8(wideToUtf8(text), mode));
}
