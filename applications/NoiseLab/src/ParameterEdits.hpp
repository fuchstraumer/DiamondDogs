#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_PARAMETER_EDITS_HPP
#define DIAMOND_DOGS_NOISE_LAB_PARAMETER_EDITS_HPP
#include <cstdint>
#include <span>

namespace cc
{
    class ParamsBox;
}

namespace dd::ui
{
    struct EditProposal;
}

namespace graphdoc
{
    class GraphDocument;
}

namespace noise_lab
{

/** Makes the edits that an Inspector proposes. A drag is one undo step: the first preview opens it, and the commit closes
 * it. The target of a proposal is the id of a node, or k_SettingsTarget for the settings of the graph. */
class ParameterEdits
{
public:
    static constexpr uint64_t k_SettingsTarget{ 0u };

    // Changes edited where the plain result of an edit is not useful, for example a list that got a new element.
    using RepairFunction = void (*)(const cc::ParamsBox& before, cc::ParamsBox& edited);

    // document must outlive this object.
    ParameterEdits(graphdoc::GraphDocument& document, RepairFunction repair) noexcept;

    /** Call this once for each time that the Inspector draws, also without proposals. is_held is true while the author
     * holds a control. A step does not stay open without that: an Inspector that no longer draws the control, because
     * another node is selected, sends no commit. */
    void Apply(std::span<const dd::ui::EditProposal> proposals, bool is_held);
    /** Closes the step of a drag. Everything else that opens a step must call this first. */
    void Finish();

private:
    void applyOne(const dd::ui::EditProposal& proposal);

    graphdoc::GraphDocument* document{ nullptr };
    RepairFunction repair{ nullptr };
    uint64_t stepTarget{ 0u };
    bool hasStep{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_PARAMETER_EDITS_HPP
