#pragma once
#ifndef DIAMOND_DOGS_LOOM_FREEZE_TRIGGER_SETS_HPP
#define DIAMOND_DOGS_LOOM_FREEZE_TRIGGER_SETS_HPP
#include "freeze/FreezeContext.hpp"

// TriggerSets.cpp: what one Trigger call fires (sequences, pass groups, AddIterated families), and the rules of
// resource rings (DeclarePingPong, DeclareRing).
namespace loom::freeze
{

    // Runs after ResolveSequences. Fills FrozenGraph::TriggerSets. LM109 for a family count below 1. LM120 (a warning)
    // for a group with no OnTrigger pass: a Trigger of it can do nothing.
    void ResolveTriggerSets(FreezeContext& context);

    // Runs after ResolvePasses. LM109 for a ring count below 2. LM121 for a member with HistoryDepth above 0, and for
    // each BindPrevious of a member.
    void CheckRotations(FreezeContext& context);

}

#endif // !DIAMOND_DOGS_LOOM_FREEZE_TRIGGER_SETS_HPP
