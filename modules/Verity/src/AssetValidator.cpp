#include "verity/AssetValidator.hpp"
#include "containers/DenseHashMap.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    using foundation::reflect::FieldRange;
    using foundation::reflect::TypeInfo;
    using foundation::reflect::TypeKind;

    void AddDiagnostic(std::vector<VerityDiagnostic>& diagnostics,
                       DiagnosticSeverity severity,
                       VerityCode code,
                       std::string path,
                       std::string message)
    {
        VerityDiagnostic diagnostic;
        diagnostic.Severity = severity;
        diagnostic.Code = code;
        diagnostic.Path = std::move(path);
        diagnostic.Message = std::move(message);
        diagnostics.push_back(std::move(diagnostic));
    }

    std::string JoinField(const std::string& path, std::string_view name)
    {
        if (path.empty())
        {
            return std::string{ name };
        }

        std::string joined = path;
        joined.push_back('.');
        joined.append(name);
        return joined;
    }

    std::string JoinIndex(const std::string& path, int64_t index)
    {
        return path + "[" + std::to_string(index) + "]";
    }

    void CheckRange(double number,
                    const std::optional<FieldRange>& range,
                    const std::string& path,
                    std::vector<VerityDiagnostic>& diagnostics)
    {
        if (!range.has_value())
        {
            return;
        }

        if (number < range->Min || number > range->Max)
        {
            AddDiagnostic(diagnostics,
                          DiagnosticSeverity::Error,
                          VerityCode::FieldOutOfRange,
                          path,
                          "Value " + std::to_string(number) + " is outside the range " + std::to_string(range->Min) +
                              " to " + std::to_string(range->Max) + ".");
        }
    }

    void CheckFloat(double number,
                    const std::optional<FieldRange>& range,
                    const std::string& path,
                    std::vector<VerityDiagnostic>& diagnostics)
    {
        if (!std::isfinite(number))
        {
            AddDiagnostic(diagnostics,
                          DiagnosticSeverity::Error,
                          VerityCode::NonFiniteNumber,
                          path,
                          "Value is NaN or infinity.");
            return;
        }

        CheckRange(number, range, path, diagnostics);
    }

    void CheckInteger(const TypeInfo& type,
                      const void* value,
                      const std::optional<FieldRange>& range,
                      const std::string& path,
                      std::vector<VerityDiagnostic>& diagnostics)
    {
        if (!range.has_value())
        {
            return;
        }

        double number = 0.0;

        if (type.IntegerIsSigned)
        {
            switch (type.IntegerWidthBytes)
            {
            case 1:
                number = static_cast<double>(*static_cast<const int8_t*>(value));
                break;
            case 2:
                number = static_cast<double>(*static_cast<const int16_t*>(value));
                break;
            case 4:
                number = static_cast<double>(*static_cast<const int32_t*>(value));
                break;
            case 8:
                number = static_cast<double>(*static_cast<const int64_t*>(value));
                break;
            default:
                return;
            }
        }
        else
        {
            switch (type.IntegerWidthBytes)
            {
            case 1:
                number = static_cast<double>(*static_cast<const uint8_t*>(value));
                break;
            case 2:
                number = static_cast<double>(*static_cast<const uint16_t*>(value));
                break;
            case 4:
                number = static_cast<double>(*static_cast<const uint32_t*>(value));
                break;
            case 8:
                number = static_cast<double>(*static_cast<const uint64_t*>(value));
                break;
            default:
                return;
            }
        }

        CheckRange(number, range, path, diagnostics);
    }

    // range is the Range of the field that holds this value. A container passes it on to its elements
    void WalkValue(const TypeInfo& type,
                   const void* value,
                   const std::optional<FieldRange>& range,
                   const std::string& path,
                   std::vector<VerityDiagnostic>& diagnostics)
    {
        if (value == nullptr)
        {
            return;
        }

        switch (type.Kind)
        {
        case TypeKind::Int:
            CheckInteger(type, value, range, path, diagnostics);
            break;
        case TypeKind::Float32:
            CheckFloat(static_cast<double>(*static_cast<const float*>(value)), range, path, diagnostics);
            break;
        case TypeKind::Float64:
            CheckFloat(*static_cast<const double*>(value), range, path, diagnostics);
            break;
        case TypeKind::Struct:
            for (const foundation::reflect::FieldInfo& field : type.Fields)
            {
                if (field.Type == nullptr)
                {
                    continue;
                }

                WalkValue(field.Type(),
                          foundation::reflect::FieldAddress(field, value),
                          field.Metadata.Range,
                          JoinField(path, field.Name),
                          diagnostics);
            }
            break;
        case TypeKind::Sequence:
        {
            if (type.Element == nullptr || type.ElementCount == nullptr || type.ElementAt == nullptr)
            {
                break;
            }

            const int64_t count = type.ElementCount(value);

            for (int64_t index = 0; index < count; ++index)
            {
                WalkValue(type.Element(), type.ElementAt(value, index), range, JoinIndex(path, index), diagnostics);
            }
            break;
        }
        case TypeKind::Optional:
        {
            if (type.Element == nullptr || type.OptionalValue == nullptr)
            {
                break;
            }

            WalkValue(type.Element(), type.OptionalValue(value), range, path, diagnostics);
            break;
        }
        case TypeKind::Variant:
        {
            if (type.ActiveIndex == nullptr || type.ActiveValue == nullptr)
            {
                break;
            }

            const int32_t active = type.ActiveIndex(value);

            if (active < 0 || active >= static_cast<int32_t>(type.Alternatives.size()))
            {
                break;
            }

            WalkValue(type.Alternatives[static_cast<size_t>(active)](), type.ActiveValue(value), range, path, diagnostics);
            break;
        }
        default:
            break;
        }
    }

    struct PathSlot
    {
        int32_t FirstIndex{ -1 };
        int32_t Count{ 0 };
    };

    using IdMap = foundation::DenseHashMap<AssetId, int32_t, AssetIdHasher>;
    using DuplicateIdSet = foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher>;
    using PathMap = foundation::DenseHashMap<std::string, PathSlot>;

    std::string DescribeId(const AssetId& id)
    {
        return id.ToUuidString();
    }

    void ValidateRefs(std::span<ProjectAssetEntry> assets,
                      const IdMap& idToIndex,
                      const DuplicateIdSet& duplicateIds,
                      const PathMap& pathToSlot,
                      std::vector<VerityDiagnostic>& diagnostics)
    {
        for (ProjectAssetEntry& entry : assets)
        {
            for (AssetRefRecord& ref : entry.Refs)
            {
                const std::string refPath = entry.DiskPath + ":" + ref.FieldPath;
                const char* kind = ref.IsLink ? "Link" : "Ref";

                if (ref.WasPathOnly)
                {
                    const auto slotIter = pathToSlot.find(ref.PathHint);

                    if (slotIter == pathToSlot.end() || slotIter->second.Count != 1)
                    {
                        const bool ambiguous = slotIter != pathToSlot.end();
                        AddDiagnostic(diagnostics,
                                      DiagnosticSeverity::Error,
                                      VerityCode::MissingRefTarget,
                                      refPath,
                                      std::string{ kind } + " path \"" + ref.PathHint +
                                          (ambiguous ? "\" matches more than one asset." : "\" matches no asset."));
                        continue;
                    }

                    ref.TargetId = assets[static_cast<size_t>(slotIter->second.FirstIndex)].Document.Header.Id;
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Warning,
                                  VerityCode::PathOnlyRefRepaired,
                                  refPath,
                                  std::string{ kind } + " had a path and no id. The id " + DescribeId(ref.TargetId) +
                                      " was filled in.");
                }

                if (duplicateIds.find(ref.TargetId) != duplicateIds.end())
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::DuplicateAssetId,
                                  refPath,
                                  std::string{ kind } + " target " + DescribeId(ref.TargetId) +
                                      " is ambiguous because multiple assets share that id.");
                    continue;
                }

                const auto targetIter = idToIndex.find(ref.TargetId);

                if (targetIter == idToIndex.end() || targetIter->second < 0)
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::MissingRefTarget,
                                  refPath,
                                  std::string{ kind } + " target " + DescribeId(ref.TargetId) + " does not exist.");
                    continue;
                }

                const ProjectAssetEntry& target = assets[static_cast<size_t>(targetIter->second)];

                if (!ref.ExpectedType.empty() && target.Document.Header.Type != ref.ExpectedType)
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::RefTypeMismatch,
                                  refPath,
                                  std::string{ kind } + " expects type \"" + ref.ExpectedType + "\" but the target has type \"" +
                                      target.Document.Header.Type + "\".");
                }

                if (!ref.PathHint.empty() && ref.PathHint != target.LogicalPath)
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Warning,
                                  VerityCode::StalePathHint,
                                  refPath,
                                  std::string{ kind } + " path hint \"" + ref.PathHint + "\" differs from the target path \"" +
                                      target.LogicalPath + "\".");
                }
            }
        }
    }

    // next[i] is the index that entry i points to, or -1. Every entry has at most one next, so each cycle is
    // found once: when the walk meets an entry that is on its own path
    void ReportCycles(std::span<ProjectAssetEntry> assets,
                      const std::vector<int32_t>& next,
                      VerityCode code,
                      std::string_view what,
                      std::vector<VerityDiagnostic>& diagnostics)
    {
        // 0 unseen, 1 on the current walk, 2 done
        std::vector<uint8_t> state(next.size(), 0);

        for (size_t start = 0; start < next.size(); ++start)
        {
            if (state[start] != 0)
            {
                continue;
            }

            std::vector<size_t> walk;
            int32_t current = static_cast<int32_t>(start);

            while (current >= 0 && state[static_cast<size_t>(current)] == 0)
            {
                state[static_cast<size_t>(current)] = 1;
                walk.push_back(static_cast<size_t>(current));
                current = next[static_cast<size_t>(current)];
            }

            if (current >= 0 && state[static_cast<size_t>(current)] == 1)
            {
                std::string members;
                size_t first = 0;

                while (walk[first] != static_cast<size_t>(current))
                {
                    ++first;
                }

                for (size_t position = first; position < walk.size(); ++position)
                {
                    members += assets[walk[position]].DiskPath;
                    members += " -> ";
                }

                members += assets[static_cast<size_t>(current)].DiskPath;

                AddDiagnostic(diagnostics,
                              DiagnosticSeverity::Error,
                              code,
                              assets[static_cast<size_t>(current)].DiskPath,
                              std::string{ what } + " cycle: " + members);
            }

            for (const size_t index : walk)
            {
                state[index] = 2;
            }
        }
    }

    void ValidateLinks(std::span<ProjectAssetEntry> assets,
                       const IdMap& idToIndex,
                       const DuplicateIdSet& duplicateIds,
                       const TypeRegistry& registry,
                       std::vector<VerityDiagnostic>& diagnostics)
    {
        const size_t count = assets.size();
        std::vector<int32_t> prototypeNext(count, -1);
        std::vector<int32_t> containerNext(count, -1);

        for (size_t index = 0; index < count; ++index)
        {
            const ProjectAssetEntry& entry = assets[index];
            const AssetHeader& header = entry.Document.Header;
            const RegisteredType* entryType = registry.FindByName(header.Type);

            if (header.Prototype.has_value())
            {
                if (entryType != nullptr && entryType->Storage == StorageKind::Container)
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::InvalidStorageKind,
                                  entry.DiskPath,
                                  "Container assets cannot have a prototype.");
                }
                else if (entryType != nullptr && !entryType->AllowPrototype)
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::PrototypeNotAllowed,
                                  entry.DiskPath,
                                  "Asset type \"" + header.Type + "\" does not allow prototypes.");
                }
                else if (duplicateIds.find(*header.Prototype) != duplicateIds.end())
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::DuplicateAssetId,
                                  entry.DiskPath,
                                  "Prototype " + DescribeId(*header.Prototype) +
                                      " is ambiguous because multiple assets share that id.");
                }
                else
                {
                    const auto iter = idToIndex.find(*header.Prototype);

                    if (iter == idToIndex.end() || iter->second < 0)
                    {
                        AddDiagnostic(diagnostics,
                                      DiagnosticSeverity::Error,
                                      VerityCode::MissingRefTarget,
                                      entry.DiskPath,
                                      "Prototype " + DescribeId(*header.Prototype) + " does not exist.");
                    }
                    else if (assets[static_cast<size_t>(iter->second)].Document.Header.Type != header.Type)
                    {
                        AddDiagnostic(diagnostics,
                                      DiagnosticSeverity::Error,
                                      VerityCode::RefTypeMismatch,
                                      entry.DiskPath,
                                      "Prototype has type \"" + assets[static_cast<size_t>(iter->second)].Document.Header.Type +
                                          "\" but the asset has type \"" + header.Type + "\".");
                    }
                    else
                    {
                        prototypeNext[index] = iter->second;
                    }
                }
            }

            if (header.ContainerId.IsValid())
            {
                if (duplicateIds.find(header.ContainerId) != duplicateIds.end())
                {
                    AddDiagnostic(diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::DuplicateAssetId,
                                  entry.DiskPath,
                                  "Container " + DescribeId(header.ContainerId) +
                                      " is ambiguous because multiple assets share that id.");
                }
                else
                {
                    const auto iter = idToIndex.find(header.ContainerId);

                    if (iter == idToIndex.end() || iter->second < 0)
                    {
                        AddDiagnostic(diagnostics,
                                      DiagnosticSeverity::Error,
                                      VerityCode::MissingRefTarget,
                                      entry.DiskPath,
                                      "Container " + DescribeId(header.ContainerId) + " does not exist.");
                    }
                    else
                    {
                        const ProjectAssetEntry& container = assets[static_cast<size_t>(iter->second)];
                        const RegisteredType* containerType = registry.FindByName(container.Document.Header.Type);

                        if (containerType != nullptr && containerType->Storage != StorageKind::Container)
                        {
                            AddDiagnostic(diagnostics,
                                          DiagnosticSeverity::Error,
                                          VerityCode::RefTypeMismatch,
                                          entry.DiskPath,
                                          "Container target \"" + container.DiskPath + "\" has non-container type \"" +
                                              container.Document.Header.Type + "\".");
                        }
                        else
                        {
                            containerNext[index] = iter->second;
                        }
                    }
                }
            }
        }

        ReportCycles(assets, prototypeNext, VerityCode::PrototypeCycle, "Prototype", diagnostics);
        ReportCycles(assets, containerNext, VerityCode::ContainerCycle, "Container", diagnostics);
    }
} // namespace

void ValidateTypedValueErased(const foundation::reflect::TypeInfo& type,
                              const void* value,
                              std::vector<VerityDiagnostic>& diagnostics)
{
    WalkValue(type, value, std::nullopt, std::string{}, diagnostics);
}

void ValidateRegisteredValue(const RegisteredType& registered,
                             const void* value,
                             std::vector<VerityDiagnostic>& diagnostics)
{
    if (registered.TypeInfo != nullptr)
    {
        ValidateTypedValueErased(*registered.TypeInfo, value, diagnostics);
    }

    if (registered.Validator != nullptr)
    {
        registered.Validator(value, diagnostics);
    }
}

ValidationResult ValidateProject(std::span<ProjectAssetEntry> assets,
                                 const TypeRegistry& registry,
                                 const BlobStore* blob_store)
{
    ValidationResult result;
    IdMap idToIndex;
    DuplicateIdSet duplicateIds;
    PathMap pathToSlot;

    for (size_t index = 0; index < assets.size(); ++index)
    {
        const ProjectAssetEntry& entry = assets[index];
        const AssetId& id = entry.Document.Header.Id;
        const auto found = idToIndex.find(id);

        if (found != idToIndex.end())
        {
            const int32_t firstIndex = found->second >= 0 ? found->second : -1;
            const std::string firstPath =
                firstIndex >= 0 ? assets[static_cast<size_t>(firstIndex)].DiskPath : std::string{ "an earlier asset" };
            found->second = -1;
            duplicateIds.emplace(id, static_cast<uint8_t>(1));
            AddDiagnostic(result.Diagnostics,
                          DiagnosticSeverity::Error,
                          VerityCode::DuplicateAssetId,
                          entry.DiskPath,
                          "Asset id " + DescribeId(id) + " is used by both \"" + firstPath + "\" and \"" +
                              entry.DiskPath + "\".");
        }
        else
        {
            idToIndex.emplace(id, static_cast<int32_t>(index));
        }

        PathSlot& slot = pathToSlot[entry.LogicalPath];

        if (slot.Count == 0)
        {
            slot.FirstIndex = static_cast<int32_t>(index);
        }

        ++slot.Count;
    }

    ValidateRefs(assets, idToIndex, duplicateIds, pathToSlot, result.Diagnostics);
    ValidateLinks(assets, idToIndex, duplicateIds, registry, result.Diagnostics);

    if (blob_store != nullptr)
    {
        for (const ProjectAssetEntry& entry : assets)
        {
            for (const BlobRef& blob : entry.Blobs)
            {
                if (!blob_store->Exists(blob.Digest))
                {
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::BlobNotFound,
                                  entry.DiskPath,
                                  "Blob " + blob.Digest.ToHex() + " is not in the blob store.");
                }
            }
        }
    }

    return result;
}

ValidationResult ValidateSnapshotDelta(const Snapshot& next_snapshot,
                                       std::span<const AssetId> modified_ids,
                                       std::span<const AssetId> deleted_ids,
                                       const TypeRegistry& registry,
                                       const BlobStore* blob_store)
{
    ValidationResult result;

    if (modified_ids.empty() && deleted_ids.empty())
    {
        return result;
    }

    struct AffectedEntry
    {
        AssetId Id{};
        const AssetSnapshot* Asset{ nullptr };
    };

    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> affectedSet;
    std::vector<AffectedEntry> affected;
    affected.reserve(modified_ids.size() + deleted_ids.size());

    auto enqueueAffected = [&next_snapshot, &affectedSet, &affected](const AssetId& id)
    {
        if (!id.IsValid() || affectedSet.find(id) != affectedSet.end())
        {
            return;
        }

        const AssetSnapshot* asset = next_snapshot.Find(id);

        if (asset == nullptr)
        {
            return;
        }

        affectedSet.emplace(id, static_cast<uint8_t>(1));
        affected.push_back(AffectedEntry{ .Id = id, .Asset = asset });
    };

    for (const AssetId& id : modified_ids)
    {
        enqueueAffected(id);

        const auto refDeps = next_snapshot.RefDependents.find(id);

        if (refDeps != next_snapshot.RefDependents.end())
        {
            for (const AssetId& depId : refDeps->second)
            {
                enqueueAffected(depId);
            }
        }
    }

    for (const AssetId& id : deleted_ids)
    {
        const auto refDeps = next_snapshot.RefDependents.find(id);

        if (refDeps != next_snapshot.RefDependents.end())
        {
            for (const AssetId& depId : refDeps->second)
            {
                enqueueAffected(depId);
            }
        }
    }

    // BFS reverse prototype descendants of all modified and deleted assets.
    std::vector<AssetId> protoQueue;
    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> protoVisited;

    auto seedProto = [&protoQueue, &protoVisited](const AssetId& id)
    {
        if (id.IsValid() && protoVisited.find(id) == protoVisited.end())
        {
            protoVisited.emplace(id, static_cast<uint8_t>(1));
            protoQueue.push_back(id);
        }
    };

    for (const AssetId& id : modified_ids)
    {
        seedProto(id);
    }

    for (const AssetId& id : deleted_ids)
    {
        seedProto(id);
    }

    for (size_t head = 0; head < protoQueue.size(); ++head)
    {
        const auto protoDeps = next_snapshot.ProtoDependents.find(protoQueue[head]);

        if (protoDeps == next_snapshot.ProtoDependents.end())
        {
            continue;
        }

        for (const AssetId& childId : protoDeps->second)
        {
            enqueueAffected(childId);

            if (protoVisited.find(childId) == protoVisited.end())
            {
                protoVisited.emplace(childId, static_cast<uint8_t>(1));
                protoQueue.push_back(childId);
            }
        }
    }

    std::ranges::sort(affected,
                      [](const AffectedEntry& left, const AffectedEntry& right) noexcept
                      {
                          return left.Id < right.Id;
                      });

    bool needPathMap = false;

    for (const AffectedEntry& item : affected)
    {
        for (const AssetRefRecord& ref : item.Asset->Refs)
        {
            if (ref.WasPathOnly)
            {
                needPathMap = true;
                break;
            }
        }

        if (needPathMap)
        {
            break;
        }
    }

    foundation::DenseHashMap<std::string, std::pair<AssetId, int32_t>> pathCounts;

    if (needPathMap)
    {
        for (const auto& [id, assetPtr] : next_snapshot.Assets)
        {
            if (assetPtr == nullptr)
            {
                continue;
            }

            auto& slot = pathCounts[assetPtr->LogicalPath];

            if (slot.second == 0)
            {
                slot.first = id;
            }

            ++slot.second;
        }
    }

    for (const AffectedEntry& item : affected)
    {
        const AssetSnapshot* entry = item.Asset;

        for (const AssetRefRecord& ref : entry->Refs)
        {
            const std::string refPath = entry->DiskPath + ":" + ref.FieldPath;
            const char* kind = ref.IsLink ? "Link" : "Ref";
            AssetId targetId = ref.TargetId;

            if (ref.WasPathOnly)
            {
                const auto slotIter = pathCounts.find(ref.PathHint);

                if (slotIter == pathCounts.end() || slotIter->second.second != 1)
                {
                    const bool ambiguous = slotIter != pathCounts.end();
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::MissingRefTarget,
                                  refPath,
                                  std::string{ kind } + " path \"" + ref.PathHint +
                                      (ambiguous ? "\" matches more than one asset." : "\" matches no asset."));
                    continue;
                }

                targetId = slotIter->second.first;
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Warning,
                              VerityCode::PathOnlyRefRepaired,
                              refPath,
                              std::string{ kind } + " had a path and no id. The id " + DescribeId(targetId) +
                                  " was filled in.");
            }

            const AssetSnapshot* target = next_snapshot.Find(targetId);

            if (target == nullptr)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Error,
                              VerityCode::MissingRefTarget,
                              refPath,
                              std::string{ kind } + " target " + DescribeId(targetId) + " does not exist.");
                continue;
            }

            if (!ref.ExpectedType.empty() && target->Document.Header.Type != ref.ExpectedType)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Error,
                              VerityCode::RefTypeMismatch,
                              refPath,
                              std::string{ kind } + " expects type \"" + ref.ExpectedType +
                                  "\" but the target has type \"" + target->Document.Header.Type + "\".");
            }

            if (!ref.PathHint.empty() && ref.PathHint != target->LogicalPath)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Warning,
                              VerityCode::StalePathHint,
                              refPath,
                              std::string{ kind } + " path hint \"" + ref.PathHint +
                                  "\" differs from the target path \"" + target->LogicalPath + "\".");
            }
        }
    }

    // Validate prototype and container links on affected assets.
    auto checkCycle = [&next_snapshot, &result](const AssetId& start_id,
                                                bool is_prototype,
                                                foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher>& done_set)
    {
        if (done_set.find(start_id) != done_set.end())
        {
            return;
        }

        foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> onPath;
        std::vector<AssetId> walk;
        AssetId current = start_id;

        while (current.IsValid() && done_set.find(current) == done_set.end() &&
               onPath.find(current) == onPath.end())
        {
            const AssetSnapshot* asset = next_snapshot.Find(current);

            if (asset == nullptr)
            {
                current = AssetId{};
                break;
            }

            onPath.emplace(current, static_cast<uint8_t>(1));
            walk.push_back(current);

            if (is_prototype)
            {
                if (!asset->Document.Header.Prototype.has_value())
                {
                    current = AssetId{};
                    break;
                }

                const AssetSnapshot* proto = next_snapshot.Find(*asset->Document.Header.Prototype);

                if (proto == nullptr || proto->Document.Header.Type != asset->Document.Header.Type)
                {
                    current = AssetId{};
                    break;
                }

                current = *asset->Document.Header.Prototype;
            }
            else
            {
                if (!asset->Document.Header.ContainerId.IsValid())
                {
                    current = AssetId{};
                    break;
                }

                current = asset->Document.Header.ContainerId;
            }
        }

        if (current.IsValid() && onPath.find(current) != onPath.end())
        {
            std::string members;
            size_t first = 0;

            while (first < walk.size() && walk[first] != current)
            {
                ++first;
            }

            for (size_t pos = first; pos < walk.size(); ++pos)
            {
                const AssetSnapshot* memberAsset = next_snapshot.Find(walk[pos]);
                members += memberAsset != nullptr ? memberAsset->DiskPath : walk[pos].ToUuidString();
                members += " -> ";
            }

            const AssetSnapshot* cycleAsset = next_snapshot.Find(current);
            const std::string cyclePath = cycleAsset != nullptr ? cycleAsset->DiskPath : current.ToUuidString();
            members += cyclePath;

            AddDiagnostic(result.Diagnostics,
                          DiagnosticSeverity::Error,
                          is_prototype ? VerityCode::PrototypeCycle : VerityCode::ContainerCycle,
                          cyclePath,
                          std::string{ is_prototype ? "Prototype" : "Container" } + " cycle: " + members);
        }

        for (const AssetId& visitedId : walk)
        {
            done_set.emplace(visitedId, static_cast<uint8_t>(1));
        }
    };

    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> protoCycleDone;
    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> containerCycleDone;

    for (const AffectedEntry& item : affected)
    {
        const AssetId& id = item.Id;
        const AssetSnapshot* entry = item.Asset;

        const AssetHeader& header = entry->Document.Header;
        const RegisteredType* entryType = registry.FindByName(header.Type);

        if (header.Prototype.has_value())
        {
            if (entryType != nullptr && entryType->Storage == StorageKind::Container)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Error,
                              VerityCode::InvalidStorageKind,
                              entry->DiskPath,
                              "Container assets cannot have a prototype.");
            }
            else if (entryType != nullptr && !entryType->AllowPrototype)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Error,
                              VerityCode::PrototypeNotAllowed,
                              entry->DiskPath,
                              "Asset type \"" + header.Type + "\" does not allow prototypes.");
            }
            else
            {
                const AssetSnapshot* proto = next_snapshot.Find(*header.Prototype);

                if (proto == nullptr)
                {
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::MissingRefTarget,
                                  entry->DiskPath,
                                  "Prototype " + DescribeId(*header.Prototype) + " does not exist.");
                }
                else if (proto->Document.Header.Type != header.Type)
                {
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::RefTypeMismatch,
                                  entry->DiskPath,
                                  "Prototype has type \"" + proto->Document.Header.Type +
                                      "\" but the asset has type \"" + header.Type + "\".");
                }
                else
                {
                    checkCycle(id, true, protoCycleDone);
                }
            }
        }

        if (header.ContainerId.IsValid())
        {
            const AssetSnapshot* container = next_snapshot.Find(header.ContainerId);

            if (container == nullptr)
            {
                AddDiagnostic(result.Diagnostics,
                              DiagnosticSeverity::Error,
                              VerityCode::MissingRefTarget,
                              entry->DiskPath,
                              "Container " + DescribeId(header.ContainerId) + " does not exist.");
            }
            else
            {
                const RegisteredType* containerType = registry.FindByName(container->Document.Header.Type);

                if (containerType != nullptr && containerType->Storage != StorageKind::Container)
                {
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::RefTypeMismatch,
                                  entry->DiskPath,
                                  "Container target \"" + container->DiskPath + "\" has non-container type \"" +
                                      container->Document.Header.Type + "\".");
                }
                else
                {
                    checkCycle(id, false, containerCycleDone);
                }
            }
        }

        if (blob_store != nullptr)
        {
            for (const BlobRef& blob : entry->Blobs)
            {
                if (!blob_store->Exists(blob.Digest))
                {
                    AddDiagnostic(result.Diagnostics,
                                  DiagnosticSeverity::Error,
                                  VerityCode::BlobNotFound,
                                  entry->DiskPath,
                                  "Blob " + blob.Digest.ToHex() + " is not in the blob store.");
                }
            }
        }
    }

    return result;
}
} // namespace vy
