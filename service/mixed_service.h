// service/mixed_service.h — Service-owned sidecar mapping and mixed matcher.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cstdint>
#include <string>

#include "../shared/dict_binary.h"
#include "../shared/mixed_index.h"
#include "../shared/unique_handle.h"
#include "mixed_matcher.h"

namespace pinyin_mixed {

inline std::wstring DeriveMixedSidecarPath(const std::wstring& dictPath) {
    const size_t slash = dictPath.find_last_of(L"\\/");
    const size_t dot = dictPath.rfind(L'.');
    std::wstring base = dictPath;
    if (dot != std::wstring::npos &&
        (slash == std::wstring::npos || dot > slash)) {
        base.resize(dot);
    }
    base += L"_mixed.bin";
    return base;
}

class MixedServiceIndex {
public:
    MixedServiceIndex() = default;
    MixedServiceIndex(const MixedServiceIndex&) = delete;
    MixedServiceIndex& operator=(const MixedServiceIndex&) = delete;
    ~MixedServiceIndex() { reset(); }

    bool initialize(const std::wstring& mixedPath,
                    const void* dictView,
                    uint64_t dictFileSize,
                    const BinaryDictReader& dictReader,
                    std::string* error = nullptr,
                    bool allow = true);
    void reset() noexcept;

    bool isAvailable() const noexcept { return m_available; }
    uint32_t indexVersion() const noexcept {
        return m_available ? m_reader.header().format_version : 0u;
    }
    uint64_t generationFingerprint() const noexcept {
        return m_available ? m_reader.header().source_dict_checksum : 0ull;
    }
    const MixedIndexReader& reader() const noexcept { return m_reader; }
    const MixedMatcher& matcher() const noexcept { return m_matcher; }
    MixedSearchReply search(const MixedInput& input,
                            const MixedSearchOptions& options) const;

private:
    unique_handle m_mapping;
    scoped_unmap m_view;
    MixedIndexReader m_reader;
    MixedMatcher m_matcher;
    bool m_available = false;
};

} // namespace pinyin_mixed