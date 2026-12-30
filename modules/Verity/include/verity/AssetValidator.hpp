#pragma once
#ifndef DIAMOND_DOGS_VERITY_ASSET_VALIDATOR_HPP
#define DIAMOND_DOGS_VERITY_ASSET_VALIDATOR_HPP
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityResult.hpp"
#include <span>
#include <string>
#include <vector>

namespace vy
{
/** @brief Checks the Range of every numeric field and rejects NaN and infinity. Appends one error per fault with the
 *  exact field path, for example "Orbit.Obliquity" or "Items[2].Weight". */
void ValidateTypedValueErased(const foundation::reflect::TypeInfo& type,
                              const void* value,
                              std::vector<VerityDiagnostic>& diagnostics);

/** @brief Validates a value of a registered type: the field checks, then the type's own Validator when it has one. */
void ValidateRegisteredValue(const RegisteredType& registered,
                             const void* value,
                             std::vector<VerityDiagnostic>& diagnostics);

struct ProjectAssetEntry
{
    std::string LogicalPath;
    std::string DiskPath;
    AssetDocument Document;
    std::vector<AssetRefRecord> Refs;
    std::vector<BlobRef> Blobs;
};

struct ValidationResult
{
    std::vector<VerityDiagnostic> Diagnostics;

    [[nodiscard]] bool HasErrors() const noexcept
    {
        for (const VerityDiagnostic& diagnostic : Diagnostics)
        {
            if (diagnostic.Severity == DiagnosticSeverity::Error)
            {
                return true;
            }
        }

        return false;
    }
};

/** @brief Validates the assets of a project against each other. Fills the TargetId of a path-only ref that resolves
 *  (the entry is changed in place). The registry is for type checks. blob_store may be null to skip blob checks. */
[[nodiscard]] ValidationResult ValidateProject(std::span<ProjectAssetEntry> assets,
                                               const TypeRegistry& registry,
                                               const BlobStore* blob_store);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_ASSET_VALIDATOR_HPP