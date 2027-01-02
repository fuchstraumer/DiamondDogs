#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_ASSET_INSPECTOR_PANEL_HPP
#define DIAMOND_DOGS_VERITY_UI_ASSET_INSPECTOR_PANEL_HPP
#include "EditProposal.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"
#include <memory>
#include <string>
#include <string_view>

namespace dd::ui
{
class Inspector;
}

namespace vy
{
class PreviewOverlay;
class TypeRegistry;
class VerityHost;
}

namespace vy::ui
{
class WorldEditSession;

/** @brief ImGui inspector panel that flattens and decodes the selected asset from VerityHost's pinned snapshot
 *  (applying PreviewOverlay if active) and drives dd::ui::Inspector::DrawErased into VerityProposalSink. */
class AssetInspectorPanel
{
public:
    AssetInspectorPanel();
    ~AssetInspectorPanel();

    AssetInspectorPanel(const AssetInspectorPanel&) = delete;
    AssetInspectorPanel& operator=(const AssetInspectorPanel&) = delete;

    /** @brief Draws the inspector window for selected_id using the active ImGui context. */
    void Draw(VerityHost& host,
              const TypeRegistry& registry,
              const AssetId& selected_id,
              WorldEditSession* session,
              dd::ui::Inspector& inspector);

    /** @brief Routes a single EditProposal through PreviewOverlay (for Preview) or VerityHost (for Commit).
     *  Returns true when accepted into the overlay or successfully committed. */
    [[nodiscard]] bool SubmitProposal(VerityHost& host,
                                      const TypeRegistry& registry,
                                      const AssetId& selected_id,
                                      WorldEditSession* session,
                                      const dd::ui::EditProposal& proposal);

    /** @brief Returns the asset type name decoded on the most recent Draw call. */
    [[nodiscard]] const std::string& LastDecodedType() const noexcept;

    /** @brief Returns the last diagnostic message, or empty when decoding succeeded. */
    [[nodiscard]] const std::string& LastError() const noexcept;

    /** @brief Returns the CommitResult from the most recent committed edit. */
    [[nodiscard]] const CommitResult& LastCommitResult() const noexcept;

private:
    struct DecodedCache;

    struct BridgeState
    {
        PreviewOverlay* Overlay{ nullptr };
        AssetId SelectedId{};
        std::string_view BaseDataJson;
        CommitResult LastCommit{};
    };

    void handlePreview(const dd::ui::EditProposal& proposal);
    void handleCommit(const CommitResult& result);

    BridgeState bridge;
    std::unique_ptr<DecodedCache> cache;
    std::string lastDecodedType;
    std::string lastError;
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_ASSET_INSPECTOR_PANEL_HPP
