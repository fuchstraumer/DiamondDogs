#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_WORLD_EDIT_SESSION_HPP
#define DIAMOND_DOGS_VERITY_UI_WORLD_EDIT_SESSION_HPP
#include "math/MathDouble.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/VerityIds.hpp"
#include <array>
#include <string_view>

namespace vy
{
class VerityHost;
}

namespace world
{
struct PlacedItem;
}

namespace vy::ui
{
/** @brief Result of spawning a placed item through WorldEditSession. */
struct SpawnItemResult
{
    CommitResult Commit{};
    AssetId ItemId{};

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Commit.Succeeded() && ItemId.IsValid();
    }
};

/** @brief Editor-side session wrapping a VerityHost, an editor ProposerId, and a transient PreviewOverlay.
 *  Transform drags write only into PreviewOverlay until CommitTransformDrag submits a single atomic proposal
 *  containing both Position and Rotation (1 undo step). */
class WorldEditSession
{
public:
    WorldEditSession(VerityHost& _host, ProposerId _proposer_id);

    /** @brief Creates a new world.PlacedItem asset inside level_id with the given name and sort_key. */
    [[nodiscard]] SpawnItemResult SpawnItem(const AssetId& level_id,
                                            std::string_view name,
                                            const world::PlacedItem& item,
                                            std::string_view sort_key);

    /** @brief Clears any preview overlay and commits OpDeleteAsset for item_id. */
    [[nodiscard]] CommitResult DeleteItem(const AssetId& item_id);

    /** @brief Updates the transient PreviewOverlay with a new transform (zero commits, zero disk/journal writes).
     *  Rotation is canonicalized (w >= 0). */
    void UpdateTransformPreview(const AssetId& item_id,
                                const math::Double3& position,
                                const std::array<float, 4>& rotation);

    /** @brief Removes any transient PreviewOverlay entry for item_id. */
    void CancelPreview(const AssetId& item_id);

    /** @brief Clears preview overlay and commits one atomic Proposal setting both Position and Rotation. */
    [[nodiscard]] CommitResult CommitTransformDrag(const AssetId& item_id,
                                                   const math::Double3& position,
                                                   const std::array<float, 4>& rotation);

    /** @brief Undoes the most recent commit by this session's proposer. */
    [[nodiscard]] CommitResult Undo();

    /** @brief Redoes the most recently undone commit by this session's proposer. */
    [[nodiscard]] CommitResult Redo();

    /** @brief Returns the transient PreviewOverlay owned by this session. */
    [[nodiscard]] const PreviewOverlay& Overlay() const noexcept;

    /** @brief Returns a mutable reference to the transient PreviewOverlay owned by this session. */
    [[nodiscard]] PreviewOverlay& Overlay() noexcept;

    /** @brief Returns the wrapped VerityHost. */
    [[nodiscard]] VerityHost& Host() const noexcept;

    /** @brief Returns the editor ProposerId used for commits and undo/redo. */
    [[nodiscard]] const ProposerId& Proposer() const noexcept;

    /** @brief Returns the most recent CommitResult emitted by this session. */
    [[nodiscard]] const CommitResult& LastResult() const noexcept;

private:
    VerityHost* host{ nullptr };
    ProposerId proposerId;
    PreviewOverlay previewOverlay;
    CommitResult lastResult{};
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_WORLD_EDIT_SESSION_HPP
