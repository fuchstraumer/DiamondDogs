#include "verity/Proposer.hpp"
#include <utility>

namespace vy
{
Proposer::Proposer(Committer& _committer, ProposerId _id) :
    committer{ &_committer },
    id{ std::move(_id) }
{
}

CommitResult Proposer::Undo()
{
    CommitResult result = committer->Undo(id);

    while (result.Status == CommitStatus::QueueFull)
    {
        std::this_thread::yield();
        result = committer->Undo(id);
    }

    return result;
}

CommitResult Proposer::Redo()
{
    CommitResult result = committer->Redo(id);

    while (result.Status == CommitStatus::QueueFull)
    {
        std::this_thread::yield();
        result = committer->Redo(id);
    }

    return result;
}

Revision Proposer::WaitForChange(std::span<const ReadSetEntry> watch_set)
{
    return committer->WaitForChange(watch_set);
}

SnapshotHandle Proposer::ReadSnapshot() const noexcept
{
    return committer->ReadSnapshot();
}

const ProposerId& Proposer::Id() const noexcept
{
    return id;
}
} // namespace vy
