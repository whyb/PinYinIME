// service/mixed_ipc.cpp — mode-3 request parsing and response serialization.
#include "mixed_ipc.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "../shared/mixed_input.h"

namespace pinyin_mixed {
namespace {

uint32_t ClampU32(uint64_t value) {
    return value > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
}

void ClearMixedOutput(void* base) {
    std::memset(ipcMixedReplyHeader(base), 0, sizeof(IpcMixedReplyHeader));
    std::memset(ipcMixedOutputBuf(base), 0,
                IPC_MAX_CANDIDATES * sizeof(IpcMixedCandidate));
}

void SetMixedErrorStatus(void* base,
                         IpcHeader* hdr,
                         const MixedServiceIndex& index,
                         uint64_t dictFingerprint,
                         MixedSearchStatus status,
                         uint32_t flags,
                         uint32_t errorCode,
                         const char* detail,
                         MixedIpcOutcome* outcome) {
    ClearMixedOutput(base);
    IpcMixedReplyHeader* reply = ipcMixedReplyHeader(base);
    reply->version = IPC_MIXED_REPLY_VERSION;
    reply->status = static_cast<uint32_t>(status);
    reply->flags = flags;
    reply->reserved[0] = 0;
    reply->reserved[1] = hdr->input_len;
    hdr->output_count = 0;
    hdr->output_total = 0;
    hdr->error_code = errorCode;
    hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
    hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
    hdr->reserved[9] = static_cast<uint32_t>(status);
    FillIpcReplyCapability(hdr, index.isAvailable(), dictFingerprint,
                           index.indexVersion());
    if (outcome) {
        outcome->transportStatus = IPC_STATUS_ERROR;
        outcome->errorCode = errorCode;
        outcome->mixedStatus = static_cast<uint32_t>(status);
        outcome->flags = flags;
        outcome->resultCount = 0;
        outcome->outputTotal = 0;
        outcome->searchElapsedUs = 0;
        outcome->statesExpanded = 0;
        outcome->beamPruned = 0;
        outcome->rawMatches = 0;
        outcome->serializedBytes = 0;
        (void)detail;
    }
}

} // namespace

void FillIpcReplyCapability(IpcHeader* hdr,
                            bool mixedAvailable,
                            uint64_t generationFingerprint,
                            uint32_t mixedIndexVersion) {
    if (!hdr) return;
    hdr->reserved[5] = mixedAvailable ? IPC_REPLY_CAP_MIXED_QUERY : 0u;
    hdr->reserved[6] = static_cast<uint32_t>(generationFingerprint & 0xFFFFFFFFull);
    hdr->reserved[7] = static_cast<uint32_t>(generationFingerprint >> 32);
    hdr->reserved[8] = mixedAvailable ? mixedIndexVersion : 0u;
}

void ProcessMixedIpcQuery(void* base,
                          IpcHeader* hdr,
                          const MixedServiceIndex& index,
                          uint64_t dictFingerprint,
                          const MixedSearchOptions* requestedOptions,
                          MixedIpcOutcome* outcome) {
    if (outcome) *outcome = MixedIpcOutcome{};
    if (!base || !hdr) return;
    hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
    hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;

    auto invalidRequest = [&](const char* detail) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::InvalidInput,
                            IPC_MIXED_REPLY_INVALID_INPUT,
                            IPC_ERROR_INVALID_MIXED_REQUEST, detail, outcome);
    };

    if (hdr->input_len < sizeof(IpcMixedRequest) + 1 ||
        hdr->input_len > IPC_MAX_INPUT_LEN) {
        invalidRequest("mode-3 input length is out of range");
        return;
    }

    IpcMixedRequest request;
    std::memcpy(&request, ipcMixedRequest(base), sizeof(request));
    if (request.magic != IPC_MIXED_REQUEST_MAGIC ||
        request.version != IPC_MIXED_REQUEST_VERSION ||
        request.header_size != sizeof(IpcMixedRequest) ||
        (request.flags & ~IPC_MIXED_REQUEST_FLAG_SUPPLEMENT) != 0 ||
        request.reserved[0] != 0 || request.reserved[1] != 0) {
        invalidRequest("mode-3 request header is invalid");
        return;
    }
    if (request.encoded_len == 0 || request.raw_len == 0 ||
        request.raw_len > IPC_MAX_MIXED_RAW_LEN ||
        request.boundary_count > request.raw_len ||
        request.encoded_len >= IPC_MIXED_REQUEST_DATA_SIZE ||
        hdr->input_len != sizeof(IpcMixedRequest) + request.encoded_len + 1) {
        invalidRequest("mode-3 request lengths are invalid");
        return;
    }

    const char* payload = static_cast<const char*>(ipcMixedRequestData(base));
    if (payload[request.encoded_len] != '\0' ||
        std::memchr(payload, '\0', request.encoded_len) != nullptr) {
        invalidRequest("mode-3 encoded input is not NUL-terminated");
        return;
    }

    MixedInput input;
    std::string parseError;
    if (!ParseMixedInput(std::string_view(payload, request.encoded_len),
                         &input, &parseError) ||
        input.raw.size() != request.raw_len ||
        input.boundaries.size() != request.boundary_count) {
        invalidRequest("mode-3 encoded input does not match declared lengths");
        return;
    }

    if (!index.isAvailable()) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::Unsupported,
                            0, IPC_ERROR_MIXED_UNAVAILABLE,
                            "dict_mixed.bin is unavailable", outcome);
        return;
    }

    MixedSearchOptions options = requestedOptions
        ? *requestedOptions : MixedSearchOptions{};
    if (request.flags & IPC_MIXED_REQUEST_FLAG_SUPPLEMENT) {
        options.enable_refinement = true;
    }

    MixedSearchReply reply;
    try {
        reply = index.search(input, options);
    } catch (...) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::Error, 0,
                            IPC_ERROR_INTERNAL, "mixed search allocation failure",
                            outcome);
        return;
    }

    if (reply.status == MixedSearchStatus::Unsupported) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::Unsupported, reply.flags,
                            IPC_ERROR_MIXED_UNAVAILABLE,
                            "mixed matcher is unavailable", outcome);
        return;
    }
    if (reply.status == MixedSearchStatus::InvalidInput) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::InvalidInput, reply.flags,
                            IPC_ERROR_INVALID_MIXED_REQUEST,
                            "mixed input is invalid", outcome);
        return;
    }
    if (reply.status == MixedSearchStatus::Error) {
        SetMixedErrorStatus(base, hdr, index, dictFingerprint,
                            MixedSearchStatus::Error, reply.flags,
                            IPC_ERROR_INTERNAL, "mixed search failed", outcome);
        return;
    }
    ClearMixedOutput(base);
    IpcMixedReplyHeader* replyHeader = ipcMixedReplyHeader(base);
    IpcMixedCandidate* output = ipcMixedOutputBuf(base);
    char* stringArea = ipcMixedStringArea(base);
    const size_t total = reply.full_candidates.size() + reply.prefix_candidates.size();
    bool truncated = (reply.flags & IPC_MIXED_REPLY_CANDIDATE_TRUNCATED) != 0 ||
                     total > IPC_MAX_CANDIDATES;
    MixedSearchStatus finalStatus = reply.status;
    if (truncated && finalStatus == MixedSearchStatus::Complete) {
        finalStatus = MixedSearchStatus::Partial;
    }

    uint32_t flags = reply.flags;
    uint32_t stringOffset = 0;
    uint32_t written = 0;
    auto candidateAt = [&](size_t index) -> const MixedCandidateData* {
        if (index < reply.full_candidates.size()) return &reply.full_candidates[index];
        index -= reply.full_candidates.size();
        return index < reply.prefix_candidates.size()
            ? &reply.prefix_candidates[index] : nullptr;
    };

    for (size_t i = 0; i < total && written < IPC_MAX_CANDIDATES; ++i) {
        const MixedCandidateData* candidate = candidateAt(i);
        if (!candidate || candidate->text.empty() ||
            candidate->canonical_key.empty() ||
            candidate->canonical_syllables.empty() ||
            candidate->raw_begin > candidate->raw_end ||
            candidate->raw_end > input.raw.size()) {
            truncated = true;
            continue;
        }
        const size_t needed = candidate->text.size() + 1 +
                              candidate->canonical_key.size() + 1 +
                              candidate->canonical_syllables.size() + 1;
        if (needed > IPC_MIXED_STRING_AREA_SIZE - stringOffset) {
            truncated = true;
            break;
        }
        IpcMixedCandidate& out = output[written];
        out.word_offset = IPC_MIXED_STRING_AREA_OFFSET + stringOffset;
        std::memcpy(stringArea + stringOffset, candidate->text.c_str(),
                    candidate->text.size() + 1);
        stringOffset += static_cast<uint32_t>(candidate->text.size() + 1);
        out.canonical_offset = IPC_MIXED_STRING_AREA_OFFSET + stringOffset;
        std::memcpy(stringArea + stringOffset, candidate->canonical_key.c_str(),
                    candidate->canonical_key.size() + 1);
        stringOffset += static_cast<uint32_t>(candidate->canonical_key.size() + 1);
        out.canonical_syllables_offset = IPC_MIXED_STRING_AREA_OFFSET + stringOffset;
        std::memcpy(stringArea + stringOffset, candidate->canonical_syllables.c_str(),
                    candidate->canonical_syllables.size() + 1);
        stringOffset += static_cast<uint32_t>(candidate->canonical_syllables.size() + 1);
        out.frequency = candidate->frequency;
        out.raw_begin = candidate->raw_begin;
        out.raw_end = candidate->raw_end;
        out.syllable_count = candidate->syllable_count;
        out.token_count = candidate->token_count;
        out.initial_count = candidate->initial_count;
        out.kind = static_cast<uint8_t>(candidate->kind);
        out.flags = IPC_MIXED_CANDIDATE_VALID |
                    (finalStatus == MixedSearchStatus::Partial
                         ? IPC_MIXED_CANDIDATE_SEARCH_PARTIAL : 0u);
        out.reserved = 0;
        ++written;
    }

    if (truncated) {
        flags |= IPC_MIXED_REPLY_CANDIDATE_TRUNCATED;
        if (finalStatus == MixedSearchStatus::Complete) {
            finalStatus = MixedSearchStatus::Partial;
            for (uint32_t i = 0; i < written; ++i) {
                output[i].flags |= IPC_MIXED_CANDIDATE_SEARCH_PARTIAL;
            }
        }
    }

    replyHeader->version = IPC_MIXED_REPLY_VERSION;
    replyHeader->status = static_cast<uint32_t>(finalStatus);
    replyHeader->flags = flags;
    replyHeader->result_count = written;
    replyHeader->output_total = static_cast<uint32_t>(total);
    replyHeader->best_raw_end = (std::min)(
        static_cast<uint32_t>(reply.best_raw_end), static_cast<uint32_t>(input.raw.size()));
    replyHeader->states_expanded = ClampU32(reply.states_expanded);
    replyHeader->beam_pruned = ClampU32(reply.beam_pruned);
    replyHeader->raw_matches = ClampU32(reply.raw_matches);
    replyHeader->search_elapsed_us = ClampU32(reply.search_elapsed_us);
    replyHeader->reserved[0] = static_cast<uint32_t>(
        sizeof(IpcHeader) + sizeof(IpcMixedReplyHeader) +
        written * sizeof(IpcMixedCandidate) + stringOffset);
    replyHeader->reserved[1] = hdr->input_len;

    hdr->output_count = written;
    hdr->output_total = static_cast<uint32_t>(total);
    hdr->error_code = IPC_ERROR_NONE;
    hdr->reserved[3] = IPC_PROTOCOL_ABI_VERSION;
    hdr->reserved[4] = IPC_PROTOCOL_ABI_REPLY_MAGIC;
    hdr->reserved[9] = static_cast<uint32_t>(finalStatus);
    FillIpcReplyCapability(hdr, true, dictFingerprint, index.indexVersion());

    if (outcome) {
        outcome->transportStatus = IPC_STATUS_REPLY_READY;
        outcome->errorCode = IPC_ERROR_NONE;
        outcome->mixedStatus = static_cast<uint32_t>(finalStatus);
        outcome->flags = flags;
        outcome->resultCount = written;
        outcome->outputTotal = static_cast<uint32_t>(total);
        outcome->searchElapsedUs = replyHeader->search_elapsed_us;
        outcome->statesExpanded = replyHeader->states_expanded;
        outcome->beamPruned = replyHeader->beam_pruned;
        outcome->rawMatches = replyHeader->raw_matches;
        outcome->serializedBytes = replyHeader->reserved[0];
    }
}

} // namespace pinyin_mixed