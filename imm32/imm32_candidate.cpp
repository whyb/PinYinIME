#include "imm32_candidate.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

namespace pinyin_imm32 {
namespace {

constexpr std::size_t kMaxCandidateBytes = 16u * 1024u * 1024u;

bool AddSize(std::size_t& total, std::size_t amount) {
    if (amount > kMaxCandidateBytes || total > kMaxCandidateBytes - amount) {
        return false;
    }
    total += amount;
    return true;
}

} // namespace

bool WriteCandidateList(HIMC himc, const CandidateListState& state) {
    if (!himc) return false;
    if (state.candidates.empty()) return ClearCandidateList(himc);

    const std::size_t count = state.candidates.size();
    if (count > 4096 || count > (std::numeric_limits<DWORD>::max() / sizeof(DWORD))) {
        return false;
    }

    const std::size_t headerSize =
        offsetof(CANDIDATELIST, dwOffset) + count * sizeof(DWORD);
    std::size_t textBytes = 0;
    for (const std::wstring& text : state.candidates) {
        const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        if (!AddSize(textBytes, bytes)) return false;
    }
    const std::size_t listSize = headerSize + textBytes;
    if (listSize > std::numeric_limits<DWORD>::max()) return false;

    const std::size_t totalSize = sizeof(CANDIDATEINFO) + listSize;
    if (totalSize > kMaxCandidateBytes ||
        totalSize > std::numeric_limits<DWORD>::max()) {
        return false;
    }

    const int maxIndex = static_cast<int>(count) - 1;
    const int selection = std::clamp(state.selection, 0, maxIndex);
    const int pageStart = std::clamp(state.page_start, 0, maxIndex);
    const int pageSize = std::max(1, state.page_size);

    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return false;

    HIMCC buffer = imc->hCandInfo;
    buffer = buffer
        ? ImmReSizeIMCC(buffer, static_cast<DWORD>(totalSize))
        : ImmCreateIMCC(static_cast<DWORD>(totalSize));
    if (!buffer) {
        ImmUnlockIMC(himc);
        return false;
    }
    imc->hCandInfo = buffer;

    BYTE* memory = static_cast<BYTE*>(ImmLockIMCC(buffer));
    if (!memory) {
        ImmUnlockIMC(himc);
        return false;
    }
    std::memset(memory, 0, totalSize);

    auto* info = reinterpret_cast<CANDIDATEINFO*>(memory);
    info->dwSize = static_cast<DWORD>(totalSize);
    info->dwCount = 1;
    info->dwOffset[0] = static_cast<DWORD>(sizeof(CANDIDATEINFO));
    info->dwPrivateSize = 0;
    info->dwPrivateOffset = 0;

    BYTE* listMemory = memory + sizeof(CANDIDATEINFO);
    auto* list = reinterpret_cast<CANDIDATELIST*>(listMemory);
    list->dwSize = static_cast<DWORD>(listSize);
    list->dwStyle = 0;
    list->dwCount = static_cast<DWORD>(count);
    list->dwSelection = static_cast<DWORD>(selection);
    list->dwPageStart = static_cast<DWORD>(pageStart);
    list->dwPageSize = static_cast<DWORD>(pageSize);

    std::size_t offset = headerSize;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t bytes =
            (state.candidates[i].size() + 1) * sizeof(wchar_t);
        if (offset > listSize || bytes > listSize - offset) {
            ImmUnlockIMCC(buffer);
            ImmUnlockIMC(himc);
            return false;
        }
        list->dwOffset[i] = static_cast<DWORD>(offset);
        std::memcpy(listMemory + offset, state.candidates[i].c_str(), bytes);
        offset += bytes;
    }
    if (offset != listSize) {
        ImmUnlockIMCC(buffer);
        ImmUnlockIMC(himc);
        return false;
    }

    ImmUnlockIMCC(buffer);
    ImmUnlockIMC(himc);
    return true;
}

bool ClearCandidateList(HIMC himc) {
    if (!himc) return false;
    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return false;
    if (imc->hCandInfo) {
        auto* info = static_cast<CANDIDATEINFO*>(ImmLockIMCC(imc->hCandInfo));
        if (info) {
            info->dwCount = 0;
            info->dwOffset[0] = 0;
            info->dwSize = static_cast<DWORD>(sizeof(CANDIDATEINFO));
            ImmUnlockIMCC(imc->hCandInfo);
        }
        ImmDestroyIMCC(imc->hCandInfo);
        imc->hCandInfo = nullptr;
    }
    ImmUnlockIMC(himc);
    return true;
}

void DestroyCandidateBuffer(HIMC himc) {
    if (!himc) return;
    LPINPUTCONTEXT imc = ImmLockIMC(himc);
    if (!imc) return;
    if (imc->hCandInfo) {
        ImmDestroyIMCC(imc->hCandInfo);
        imc->hCandInfo = nullptr;
    }
    ImmUnlockIMC(himc);
}

} // namespace pinyin_imm32