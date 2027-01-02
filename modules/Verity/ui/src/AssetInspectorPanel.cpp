#include "verity/ui/AssetInspectorPanel.hpp"
#include "EditProposal.hpp"
#include "Inspector.hpp"
#include "UiLayout.hpp"
#include "imgui.h"
#include "utility/Delegate.hpp"
#include "verity/AssetFile.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/ui/VerityProposalSink.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>
#include <vector>

namespace vy::ui
{
namespace
{
using Json = nlohmann::json;

[[nodiscard]] std::optional<Json> ScalarToJsonValue(const dd::ui::OwnedScalarValue& value)
{
    return std::visit(
        [](const auto& typed) -> std::optional<Json>
        {
            using T = std::decay_t<decltype(typed)>;

            if constexpr (std::is_same_v<T, std::monostate>)
            {
                return std::nullopt;
            }
            else if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, int64_t> ||
                               std::is_same_v<T, uint64_t> || std::is_same_v<T, std::string>)
            {
                return Json(typed);
            }
            else if constexpr (std::is_same_v<T, double>)
            {
                const std::optional<std::string> text = MakeDoubleJson(typed);
                if (!text.has_value())
                {
                    return std::nullopt;
                }
                return Json::parse(*text, nullptr, false);
            }
        },
        value);
}

[[nodiscard]] bool SetJsonAtPath(Json& root, std::string_view path, const Json& value)
{
    if (path.empty() || !root.is_object())
    {
        return false;
    }

    Json* cursor = &root;
    size_t pos = 0u;

    while (pos < path.size())
    {
        if (path[pos] == '.')
        {
            ++pos;
            continue;
        }

        if (path[pos] == '[')
        {
            const size_t closePos = path.find(']', pos + 1u);
            if (closePos == std::string_view::npos || !cursor->is_array())
            {
                return false;
            }

            const std::string_view indexText = path.substr(pos + 1u, closePos - pos - 1u);
            int32_t index = -1;
            const auto parsed = std::from_chars(indexText.data(), indexText.data() + indexText.size(), index);
            if (parsed.ec != std::errc{} || index < 0 || static_cast<size_t>(index) >= cursor->size())
            {
                return false;
            }

            pos = closePos + 1u;
            if (pos >= path.size())
            {
                (*cursor)[static_cast<size_t>(index)] = value;
                return true;
            }

            cursor = &((*cursor)[static_cast<size_t>(index)]);
            continue;
        }

        const size_t nextDot = path.find('.', pos);
        const size_t nextBracket = path.find('[', pos);
        size_t end = path.size();
        if (nextDot != std::string_view::npos && nextDot < end)
        {
            end = nextDot;
        }
        if (nextBracket != std::string_view::npos && nextBracket < end)
        {
            end = nextBracket;
        }

        const std::string key{ path.substr(pos, end - pos) };
        pos = end;

        if (!cursor->is_object())
        {
            return false;
        }

        if (pos >= path.size())
        {
            (*cursor)[key] = value;
            return true;
        }

        auto found = cursor->find(key);
        if (found == cursor->end())
        {
            return false;
        }

        cursor = &(*found);
    }

    return false;
}

[[nodiscard]] bool MergePreviewScalarPatch(PreviewOverlay& overlay,
                                           const AssetId& asset_id,
                                           std::string_view base_data_json,
                                           const dd::ui::EditProposal& proposal)
{
    const bool isJson = proposal.Op == dd::ui::ProposalOp::SetValueJson;

    if (proposal.Op != dd::ui::ProposalOp::SetScalar && !isJson)
    {
        return false;
    }

    std::optional<Json> scalarJson = ScalarToJsonValue(proposal.Value);

    if (const std::string* json = std::get_if<std::string>(&proposal.Value); isJson && json != nullptr)
    {
        scalarJson = Json::parse(*json, nullptr, false);
    }
    if (!scalarJson.has_value() || scalarJson->is_discarded())
    {
        return false;
    }

    Json doc;
    if (const std::string* existing = overlay.FindDataJson(asset_id); existing != nullptr)
    {
        doc = Json::parse(existing->begin(), existing->end(), nullptr, false);
    }
    else
    {
        doc = Json::parse(base_data_json.begin(), base_data_json.end(), nullptr, false);
    }

    if (doc.is_discarded() || !doc.is_object())
    {
        return false;
    }

    if (!SetJsonAtPath(doc, proposal.Path, *scalarJson))
    {
        return false;
    }

    overlay.SetDataJson(asset_id, doc.dump());
    return true;
}

[[nodiscard]] ProposerId EffectiveProposer(const WorldEditSession* session)
{
    if (session != nullptr && session->Proposer().IsValid())
    {
        return session->Proposer();
    }

    return ProposerId{ .Kind = ProposerKind::User, .Name = "editor" };
}

struct ScopedTypedValue
{
    const RegisteredType* Type{ nullptr };
    void* Value{ nullptr };

    ScopedTypedValue() noexcept = default;

    ScopedTypedValue(const RegisteredType* _type, void* _value) noexcept :
        Type{ _type },
        Value{ _value }
    {
    }

    ~ScopedTypedValue()
    {
        Reset(nullptr, nullptr);
    }

    void Reset(const RegisteredType* new_type, void* new_value) noexcept
    {
        if (Type != nullptr && Value != nullptr && Type->DestroyValue != nullptr)
        {
            Type->DestroyValue(Value);
        }

        Type = new_type;
        Value = new_value;
    }

    ScopedTypedValue(const ScopedTypedValue&) = delete;
    ScopedTypedValue& operator=(const ScopedTypedValue&) = delete;
};
} // namespace

struct AssetInspectorPanel::DecodedCache
{
    bool Valid{ false };
    AssetId SelectedId{};
    Revision SnapshotRevision{};
    uint64_t OverlayGeneration{ 0u };
    const RegisteredType* RegType{ nullptr };
    ScopedTypedValue Value{};
    ScopedTypedValue Defaults{};
    std::string TypeName;
    std::string HeaderLabel;
    std::string BaseDataJson;
    std::string Error;
};

AssetInspectorPanel::AssetInspectorPanel() :
    cache{ std::make_unique<DecodedCache>() }
{
}

AssetInspectorPanel::~AssetInspectorPanel() = default;

void AssetInspectorPanel::handlePreview(const dd::ui::EditProposal& proposal)
{
    if (bridge.Overlay == nullptr || !bridge.SelectedId.IsValid())
    {
        return;
    }

    (void)MergePreviewScalarPatch(*bridge.Overlay, bridge.SelectedId, bridge.BaseDataJson, proposal);
}

void AssetInspectorPanel::handleCommit(const CommitResult& result)
{
    bridge.LastCommit = result;

    if (bridge.Overlay != nullptr && bridge.SelectedId.IsValid())
    {
        bridge.Overlay->ClearAsset(bridge.SelectedId);
    }

    // Force a fresh decode on the next frame so a rejected edit snaps back to authoritative data.
    if (cache != nullptr)
    {
        cache->Valid = false;
    }
}

bool AssetInspectorPanel::SubmitProposal(VerityHost& host,
                                         const TypeRegistry& registry,
                                         const AssetId& selected_id,
                                         WorldEditSession* session,
                                         const dd::ui::EditProposal& proposal)
{
    if (!selected_id.IsValid())
    {
        lastError = "No asset selected.";
        return false;
    }

    const SnapshotHandle snapshot = host.ReadSnapshot();
    if (!snapshot.IsValid())
    {
        lastError = "Host snapshot is unavailable.";
        return false;
    }

    PreviewOverlay* overlay = session != nullptr ? &session->Overlay() : nullptr;
    const FlattenedAssetResult flattened = FlattenAsset(*snapshot, selected_id, registry, overlay);
    if (!flattened.Succeeded())
    {
        lastError = "Failed to flatten selected asset.";
        return false;
    }

    bridge.Overlay = overlay;
    bridge.SelectedId = selected_id;
    bridge.BaseDataJson = flattened.FlattenedDataJson;

    VerityProposalSink sink{ host.GetCommitter(), selected_id, ObjectId{ 0 }, EffectiveProposer(session) };
    sink.SetPreviewCallback(Delegate<void(const dd::ui::EditProposal&)>::Create<
                            AssetInspectorPanel, &AssetInspectorPanel::handlePreview>(this));
    sink.SetCommitCallback(Delegate<void(const CommitResult&)>::Create<
                           AssetInspectorPanel, &AssetInspectorPanel::handleCommit>(this));

    if (proposal.Commit == dd::ui::CommitKind::Preview)
    {
        if (overlay == nullptr)
        {
            return false;
        }
        return MergePreviewScalarPatch(*overlay, selected_id, flattened.FlattenedDataJson, proposal);
    }

    sink.Push(proposal);
    lastError.clear();
    return bridge.LastCommit.Succeeded();
}

void AssetInspectorPanel::Draw(VerityHost& host,
                               const TypeRegistry& registry,
                               const AssetId& selected_id,
                               WorldEditSession* session,
                               dd::ui::Inspector& inspector)
{
    const dd::ui::CompactScope compact{};

    if (!ImGui::Begin("Details"))
    {
        ImGui::End();
        return;
    }

    if (!selected_id.IsValid())
    {
        lastDecodedType.clear();
        lastError.clear();
        cache->Valid = false;
        ImGui::TextDisabled("No asset selected.");
        ImGui::End();
        return;
    }

    const SnapshotHandle snapshot = host.ReadSnapshot();

    if (!snapshot.IsValid())
    {
        lastDecodedType.clear();
        lastError = "Host snapshot is unavailable.";
        cache->Valid = false;
        ImGui::TextDisabled("%s", lastError.c_str());
        ImGui::End();
        return;
    }

    PreviewOverlay* overlay = session != nullptr ? &session->Overlay() : nullptr;
    const uint64_t overlayGeneration = overlay != nullptr ? overlay->Generation() : 0u;
    const bool cacheFresh = cache->Valid &&
                            cache->SelectedId == selected_id &&
                            cache->SnapshotRevision == snapshot->CommitRevision &&
                            cache->OverlayGeneration == overlayGeneration;

    if (!cacheFresh)
    {
        cache->Valid = false;
        cache->SelectedId = selected_id;
        cache->SnapshotRevision = snapshot->CommitRevision;
        cache->OverlayGeneration = overlayGeneration;
        cache->TypeName.clear();
        cache->HeaderLabel.clear();
        cache->BaseDataJson.clear();
        cache->Error.clear();

        const AssetSnapshot* asset = snapshot->Find(selected_id);

        if (asset == nullptr)
        {
            cache->Error = "Selected asset was not found in snapshot.";
        }
        else
        {
            const FlattenedAssetResult flattened = FlattenAsset(*snapshot, selected_id, registry, overlay);

            if (!flattened.Succeeded())
            {
                cache->Error = "Failed to flatten selected asset.";
            }
            else
            {
                const RegisteredType* regType = registry.FindByName(flattened.Type);

                if (regType == nullptr || regType->TypeInfo == nullptr ||
                    regType->CreateValue == nullptr || regType->DestroyValue == nullptr)
                {
                    cache->Error = "Asset type has no registered C++ TypeInfo: " + flattened.Type;
                }
                else
                {
                    ScopedTypedValue decoded{ regType, regType->CreateValue() };
                    std::vector<AssetRefRecord> refs;
                    std::vector<BlobRef> blobs;
                    std::vector<VerityDiagnostic> diagnostics;
                    const VerityCode decodeCode = DecodeTypedDataErased(*regType->TypeInfo,
                                                                        decoded.Value,
                                                                        flattened.FlattenedDataJson,
                                                                        refs,
                                                                        blobs,
                                                                        diagnostics);

                    if (decodeCode != VerityCode::Success)
                    {
                        cache->Error = "Failed to decode asset data for type: " + flattened.Type;
                    }
                    else
                    {
                        if (cache->RegType != regType)
                        {
                            cache->Defaults.Reset(regType, regType->CreateValue());
                            cache->RegType = regType;
                        }

                        cache->Value.Reset(regType, decoded.Value);
                        decoded.Value = nullptr;
                        cache->TypeName = flattened.Type;
                        cache->HeaderLabel = asset->Document.Header.Name.empty()
                                                 ? flattened.Type
                                                 : asset->Document.Header.Name;
                        cache->BaseDataJson = flattened.FlattenedDataJson;
                        cache->Valid = true;
                    }
                }
            }
        }

        if (cache->Valid)
        {
            lastDecodedType = cache->TypeName;
            lastError.clear();
        }
        else
        {
            lastDecodedType.clear();
            lastError = cache->Error;
        }
    }

    if (!cache->Valid)
    {
        ImGui::TextDisabled("%s", cache->Error.c_str());
        ImGui::End();
        return;
    }

    bridge.Overlay = overlay;
    bridge.SelectedId = selected_id;
    bridge.BaseDataJson = cache->BaseDataJson;

    VerityProposalSink sink{ host.GetCommitter(), selected_id, ObjectId{ 0 }, EffectiveProposer(session) };
    sink.SetPreviewCallback(Delegate<void(const dd::ui::EditProposal&)>::Create<
                            AssetInspectorPanel, &AssetInspectorPanel::handlePreview>(this));
    sink.SetCommitCallback(Delegate<void(const CommitResult&)>::Create<
                           AssetInspectorPanel, &AssetInspectorPanel::handleCommit>(this));

    inspector.DrawErased(0u,
                         cache->HeaderLabel,
                         *cache->RegType->TypeInfo,
                         cache->Value.Value,
                         cache->Defaults.Value,
                         sink,
                         dd::ui::k_NoDecorator);

    ImGui::End();
}

const std::string& AssetInspectorPanel::LastDecodedType() const noexcept
{
    return lastDecodedType;
}

const std::string& AssetInspectorPanel::LastError() const noexcept
{
    return lastError;
}

const CommitResult& AssetInspectorPanel::LastCommitResult() const noexcept
{
    return bridge.LastCommit;
}
} // namespace vy::ui
