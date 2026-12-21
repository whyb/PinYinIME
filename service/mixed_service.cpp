// service/mixed_service.cpp — read-only sidecar mapping for the Service.
#include "mixed_service.h"

#include <limits>
#include <utility>

#include "../shared/ipc_protocol.h"

namespace pinyin_mixed {

bool MixedServiceIndex::initialize(const std::wstring& mixedPath,
                                   const void* dictView,
                                   uint64_t dictFileSize,
                                   const BinaryDictReader& dictReader,
                                   std::string* error,
                                   bool allow) {
    reset();
    if (!allow) {
        SetMixedError(error, "mixed index disabled by manifest validation");
        return false;
    }
    if (!dictView || dictFileSize < sizeof(DictFileHeader) || !dictReader.isReady()) {
        SetMixedError(error, "source dictionary is not ready");
        return false;
    }
    if (mixedPath.empty()) {
        SetMixedError(error, "mixed index path is empty");
        return false;
    }

    unique_handle file(CreateFileW(
        mixedPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.valid()) {
        SetMixedError(error, "dict_mixed.bin is missing or unreadable");
        return false;
    }
    LARGE_INTEGER fileSize = {};
    if (!GetFileSizeEx(file.get(), &fileSize) || fileSize.QuadPart <= 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) >
            (std::numeric_limits<size_t>::max)()) {
        SetMixedError(error, "dict_mixed.bin has an invalid size");
        return false;
    }
    unique_handle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    if (!mapping.valid()) {
        SetMixedError(error, "cannot map dict_mixed.bin");
        return false;
    }
    void* view = MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        SetMixedError(error, "cannot view dict_mixed.bin");
        return false;
    }

    if (!m_reader.attach(view, static_cast<size_t>(fileSize.QuadPart),
                         dictView, static_cast<size_t>(dictFileSize), error)) {
        UnmapViewOfFile(view);
        return false;
    }
    if (!m_matcher.attach(m_reader, dictReader, error)) {
        m_reader = MixedIndexReader{};
        UnmapViewOfFile(view);
        return false;
    }

    m_mapping = std::move(mapping);
    m_view.reset(view);
    m_available = true;
    return true;
}

void MixedServiceIndex::reset() noexcept {
    m_available = false;
    m_matcher.reset();
    m_reader = MixedIndexReader{};
    m_view.reset();
    m_mapping.reset();
}

MixedSearchReply MixedServiceIndex::search(const MixedInput& input,
                                           const MixedSearchOptions& options) const {
    if (!m_available) {
        MixedSearchReply reply;
        reply.status = MixedSearchStatus::Unsupported;
        reply.error = "mixed index is unavailable";
        return reply;
    }
    return m_matcher.search(input, options);
}

} // namespace pinyin_mixed