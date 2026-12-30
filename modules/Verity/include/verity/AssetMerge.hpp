#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_MERGE_HPP
#define DIAMOND_DOGS_VERITY_ASSET_MERGE_HPP
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
enum class MergeStatus : uint8_t
{
    Invalid = 0,
    Clean,
    Conflict,
    Error,
};

struct MergeConflict
{
    // dotted path, for example "data.objects.2.params.Octaves". A missing side has an empty JSON string
    std::string FieldPath;
    std::string BaseJson;
    std::string OursJson;
    std::string TheirsJson;
};

struct MergeResult
{
    MergeStatus Status{ MergeStatus::Invalid };
    // always valid canonical asset JSON when Status is Clean or Conflict. A conflict keeps the "ours" value
    std::string MergedJson;
    std::vector<MergeConflict> Conflicts;
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] bool IsClean() const noexcept
    {
        return Status == MergeStatus::Clean;
    }
};

/** @brief Merges two edited versions of one asset file against their common base, key by key. Returns Error with
 *  ParseError for malformed JSON, and Error with MergeIncompatible when "id" or "type" differ. */
[[nodiscard]] MergeResult MergeAssetJson(std::string_view base_json,
                                         std::string_view ours_json,
                                         std::string_view theirs_json);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_ASSET_MERGE_HPP