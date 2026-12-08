// dll/context_model.h — Lightweight continuation-context reranking
#pragma once

#include <vector>

#include "candidate_meta.h"
#include "input_session.h"

class ContextModel {
public:
    static void Apply(
        std::vector<CandidateMeta>& candidates,
        const ContextState& context,
        const std::string& current_key);
};

