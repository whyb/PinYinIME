// dll/context_model.cpp — Uses decoder continuation hints for light reranking
#include "context_model.h"

#include <algorithm>

namespace {

bool StartsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}

} // namespace

void ContextModel::Apply(
    std::vector<CandidateMeta>& candidates,
    const ContextState& context,
    const std::string& current_key) {
    if (context.continuation_hints.empty()) {
        return;
    }
    if (!context.continuation_raw_key.empty() && !current_key.empty()) {
        const bool compatible =
            current_key.compare(0, context.continuation_raw_key.size(),
                                context.continuation_raw_key) == 0 ||
            context.continuation_raw_key.compare(0, current_key.size(), current_key) == 0;
        if (!compatible) {
            return;
        }
    }

    for (CandidateMeta& candidate : candidates) {
        double evidence = 0.0;
        for (const auto& hint : context.continuation_hints) {
            double local = 0.0;
            if (candidate.text == hint.first) {
                local = 0.60;
            } else if (!hint.first.empty() &&
                       StartsWith(candidate.text, hint.first)) {
                local = 0.30;
            } else if (!candidate.text.empty() &&
                       StartsWith(hint.first, candidate.text)) {
                local = 0.15;
            }
            if (local > 0.0) {
                const double scaled = local *
                    std::clamp(hint.second / 3.0, 0.0, 1.0);
                evidence = std::max(evidence, scaled);
            }
        }
        candidate.score.context_score = std::clamp(evidence, 0.0, 0.75);
        candidate.score.total_score =
            candidate.score.path_score + candidate.score.context_score;
    }
}

