#include "ParameterEdits.hpp"
#include "EditProposal.hpp"
#include "GraphDocument.hpp"
#include "ParamsBox.hpp"
#include <algorithm>
#include <utility>

namespace noise_lab
{

ParameterEdits::ParameterEdits(graphdoc::GraphDocument& document, RepairFunction repair) noexcept :
    document{ &document },
    repair{ repair }
{
}

void ParameterEdits::Apply(std::span<const dd::ui::EditProposal> proposals, bool is_held)
{
    for (const dd::ui::EditProposal& proposal : proposals)
    {
        applyOne(proposal);
    }

    // one commit can have several proposals, for example the channels of a color
    const bool isCommitted = std::ranges::contains(proposals, dd::ui::CommitKind::Commit, &dd::ui::EditProposal::Commit);

    if (isCommitted || !is_held)
    {
        Finish();
    }
}

void ParameterEdits::Finish()
{
    if (hasStep)
    {
        hasStep = false;
        document->EndStep();
    }
}

void ParameterEdits::applyOne(const dd::ui::EditProposal& proposal)
{
    const bool isSettings = proposal.TargetId == k_SettingsTarget;
    const graphdoc::NodeId node{ static_cast<uint32_t>(proposal.TargetId) };
    const graphdoc::DocumentNode* const found = isSettings ? nullptr : document->Find(node);

    if (!isSettings && found == nullptr)
    {
        return;
    }

    const cc::ParamsBox before = isSettings ? document->Settings() : found->Params;
    cc::ParamsBox edited = before;

    if (!dd::ui::ApplyEditProposal(edited.Type(), edited.MutableData(), proposal))
    {
        return;
    }

    if (repair != nullptr)
    {
        repair(before, edited);
    }

    if (hasStep && stepTarget != proposal.TargetId)
    {
        Finish();
    }

    if (!hasStep)
    {
        document->BeginStep();
        hasStep = true;
        stepTarget = proposal.TargetId;
    }

    // the copy has the type of the original, and the node was found above
    [[maybe_unused]] const graphdoc::EditResult result =
        isSettings ? document->SetSettings(std::move(edited)) : document->SetParams(node, std::move(edited));
}

}
