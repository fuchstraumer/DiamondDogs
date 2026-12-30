#include "verity/Proposal.hpp"
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace vy
{
static_assert(std::is_nothrow_move_constructible_v<ProposerId>, "ProposerId must move without throwing");
static_assert(std::is_nothrow_move_assignable_v<ProposerId>, "ProposerId must move without throwing");

std::string_view ToString(ProposerKind kind) noexcept
{
    switch (kind)
    {
    case ProposerKind::Invalid:
        return "Invalid";
    case ProposerKind::User:
        return "User";
    case ProposerKind::Agent:
        return "Agent";
    case ProposerKind::Disk:
        return "Disk";
    case ProposerKind::System:
        return "System";
    }

    return "Unknown";
}

std::string_view ToString(CommitStatus status) noexcept
{
    switch (status)
    {
    case CommitStatus::Invalid:
        return "Invalid";
    case CommitStatus::Committed:
        return "Committed";
    case CommitStatus::Stale:
        return "Stale";
    case CommitStatus::InvalidProposal:
        return "InvalidProposal";
    case CommitStatus::QueueFull:
        return "QueueFull";
    }

    return "Unknown";
}

bool ProposerId::IsValid() const noexcept
{
    return Kind != ProposerKind::Invalid && !Name.empty();
}

size_t ProposerIdHasher::operator()(const ProposerId& id) const noexcept
{
    const size_t nameHash = std::hash<std::string_view>{}(std::string_view{ id.Name });
    const size_t kindHash = static_cast<size_t>(id.Kind) * size_t{ 0x9E3779B97F4A7C15ull };

    // a 64-bit mix of both, so that User "a" and Agent "a" land in different buckets
    return nameHash ^ (kindHash + size_t{ 0x7F4A7C15ull } + (nameHash << 6) + (nameHash >> 2));
}

bool ProposalMachine::IsFinal() const noexcept
{
    return Is<StateCommitted>() || Is<StateInvalid>();
}

std::string MakeBoolJson(bool value)
{
    return value ? "true" : "false";
}

std::string MakeIntJson(int64_t value)
{
    char buffer[32];
    const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), value);

    return std::string{ buffer, static_cast<size_t>(converted.ptr - buffer) };
}

std::string MakeUintJson(uint64_t value)
{
    char buffer[32];
    const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), value);

    return std::string{ buffer, static_cast<size_t>(converted.ptr - buffer) };
}

std::optional<std::string> MakeDoubleJson(double value)
{
    if (!std::isfinite(value))
    {
        return std::nullopt;
    }

    char buffer[64];
    const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
    std::string text{ buffer, static_cast<size_t>(converted.ptr - buffer) };

    if (text.find_first_of(".eE") == std::string::npos)
    {
        text += ".0";
    }

    return text;
}

std::string MakeStringJson(std::string_view text)
{
    return nlohmann::json(std::string{ text })
        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}
} // namespace vy
