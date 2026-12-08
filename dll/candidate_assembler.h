// dll/candidate_assembler.h — Merges decoder candidates with fallback candidates
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "candidate_meta.h"
#include "lattice_decoder.h"

class CandidateAssembler {
public:
    static CandidateMeta MakeFallback(
        const std::string& text,
        int frequency,
        std::size_t raw_length);

    static std::vector<CandidateMeta> Assemble(
        LatticeResult lattice,
        std::vector<CandidateMeta> fallback,
        std::size_t max_full,
        std::size_t max_prefix,
        std::size_t max_total);
};

