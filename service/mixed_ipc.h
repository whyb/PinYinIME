// service/mixed_ipc.h — mode-3 request parsing and response serialization.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cstdint>

#include "../shared/ipc_protocol.h"
#include "mixed_service.h"

namespace pinyin_mixed {

struct MixedIpcOutcome {
    IpcStatus transportStatus = IPC_STATUS_REPLY_READY;
    uint32_t errorCode = IPC_ERROR_NONE;
    uint32_t mixedStatus = static_cast<uint32_t>(MixedSearchStatus::Error);
    uint32_t flags = 0;
    uint32_t resultCount = 0;
    uint32_t outputTotal = 0;
    uint32_t searchElapsedUs = 0;
    uint32_t statesExpanded = 0;
    uint32_t beamPruned = 0;
    uint32_t rawMatches = 0;
    uint32_t serializedBytes = 0;
};

void FillIpcReplyCapability(IpcHeader* hdr,
                            bool mixedAvailable,
                            uint64_t generationFingerprint,
                            uint32_t mixedIndexVersion);

void ProcessMixedIpcQuery(void* base,
                          IpcHeader* hdr,
                          const MixedServiceIndex& index,
                          uint64_t dictFingerprint,
                          const MixedSearchOptions* requestedOptions,
                          MixedIpcOutcome* outcome = nullptr);

} // namespace pinyin_mixed