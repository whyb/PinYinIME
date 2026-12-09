// dll/opencc_converter.h — Long-lived OpenCC conversion service.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <memory>
#include <mutex>
#include <string>

#include <opencc/src/SimpleConverter.hpp>

#include "../shared/pinyin_settings.h"

class OpenCCConverter {
public:
    OpenCCConverter() = default;
    ~OpenCCConverter();
    OpenCCConverter(const OpenCCConverter&) = delete;
    OpenCCConverter& operator=(const OpenCCConverter&) = delete;

    void initialize(const std::wstring& openccDirectory);
    std::string convertUtf8(const std::string& text, ChineseConversion mode);
    std::wstring convertWide(const std::wstring& text, ChineseConversion mode);

private:
    std::unique_ptr<opencc::SimpleConverter>* slotFor(ChineseConversion mode);
    opencc::SimpleConverter* converterFor(ChineseConversion mode);
    void clear();

    std::mutex m_mutex;
    std::wstring m_directory;
    std::unique_ptr<opencc::SimpleConverter> m_standard;
    std::unique_ptr<opencc::SimpleConverter> m_taiwan;
    std::unique_ptr<opencc::SimpleConverter> m_hongKong;
    std::unique_ptr<opencc::SimpleConverter> m_taiwanPhrases;
};
