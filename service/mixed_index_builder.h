// service/mixed_index_builder.h — T1 offline writer for dict_mixed.bin.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "mixed_index.h"

namespace pinyin_mixed {

std::string DeriveMixedIndexPath(const std::string& dictionaryPath);

bool BuildMixedIndex(const std::vector<MixedBuildEntry>& entries,
                     const DictFileHeader& sourceDictHeader,
                     uint64_t sourceDictChecksum,
                     std::vector<uint8_t>* output,
                     MixedBuildStats* stats = nullptr,
                     std::string* error = nullptr);

bool WriteMixedIndexFile(const std::string& outputPath,
                         const void* data,
                         size_t size,
                         std::string* error = nullptr);

bool BuildAndWriteMixedIndex(const std::vector<MixedBuildEntry>& entries,
                             const DictFileHeader& sourceDictHeader,
                             uint64_t sourceDictChecksum,
                             const std::string& outputPath,
                             MixedBuildStats* stats = nullptr,
                             std::string* error = nullptr);

} // namespace pinyin_mixed
