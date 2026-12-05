#include "CheckHarness.hpp"
#include "PlanetGpuErrors.hpp"
#include "PlanetSession.hpp"
#include "PlanetShaders.hpp"
#include "RhiFlags.hpp"
#include "StepChecks.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <vector>

// PlanetGenCheck: targeted HEALPix GPU unit checks (healpix, collide, plumes, front-jfa) with Full validation.
namespace
{
    struct CheckOptions
    {
        std::filesystem::path FrontSnapshot;
        std::vector<planet::NamedCheck> Checks;
        uint32_t SubgroupCap{ 1u };
    };

    [[nodiscard]] std::optional<CheckOptions> ParseOptions(std::span<char* const> arguments);
}

int main(int argc, char* argv[])
{
    const std::span<char* const> arguments{ argv, static_cast<size_t>(argc) };
    const std::optional<CheckOptions> options = ParseOptions(arguments);

    if (!options.has_value())
    {
        return 1;
    }

    const std::unique_ptr<planet::PlanetSession> session = planet::PlanetSession::Start(
        arguments, { "PlanetGenCheck", rhi::ValidationLayers::Full, planet::ConfigFileMode::Read, {} });

    if (session == nullptr)
    {
        return 1;
    }

    const planet::PlanetGpuResult<std::unique_ptr<planet::PlanetShaders>> preferred =
        session->CreateShaders(planet::CrustFlagChoice::BestForDevice, options->SubgroupCap, planet::AllCheckEntryPoints());

    if (!preferred.has_value())
    {
        std::println(stderr, "the device runs no variant of {}", planet::k_PlanetModuleName);
        return 1;
    }

    std::println("PlanetGenCheck: device prefers crust flags in {}", planet::ToString((*preferred)->CrustFlags()));
    std::vector<planet::NamedCheck> checksToRun;

    if (!options->Checks.empty())
    {
        checksToRun = options->Checks;
    }
    else
    {
        const std::span<const planet::NamedCheck> defaults = planet::DefaultChecks();
        checksToRun.assign(defaults.begin(), defaults.end());

        if (!options->FrontSnapshot.empty())
        {
            const std::span<const planet::NamedCheck> all = planet::AllChecks();
            const auto found = std::ranges::find(all, std::string_view{ "front-jfa" }, &planet::NamedCheck::Name);

            if (found != all.end())
            {
                checksToRun.push_back(*found);
            }
        }
    }

    constexpr planet::CrustFlagChoice k_Storages[]{ planet::CrustFlagChoice::Bytes, planet::CrustFlagChoice::Words };
    bool passed = true;

    for (const planet::CrustFlagChoice storage : k_Storages)
    {
        const std::string_view storageName = storage == planet::CrustFlagChoice::Bytes ? "bytes" : "words";
        const planet::PlanetGpuResult<std::unique_ptr<planet::PlanetShaders>> probe =
            session->CreateShaders(storage, options->SubgroupCap, planet::AllCheckEntryPoints());

        if (!probe.has_value() && probe.error() == planet::PlanetGpuError::NoVariantFitsDevice)
        {
            std::println("crust flags in {}: SKIP, the device cannot run this variant", storageName);
            continue;
        }

        if (!probe.has_value())
        {
            return 1;
        }

        std::println("crust flags in {} (SUBGROUP_CAP={}):", storageName, options->SubgroupCap);
        planet::CheckContext context{ *session, storage, options->SubgroupCap, options->FrontSnapshot };

        for (const planet::NamedCheck& check : checksToRun)
        {
            const bool checkPassed = check.Run(context);
            std::println("{} [{}]: {}", check.Name, storageName, checkPassed ? "PASS" : "FAIL");
            passed = passed && checkPassed;
        }
    }

    return passed ? 0 : 1;
}

namespace
{
    std::optional<CheckOptions> ParseOptions(std::span<char* const> arguments)
    {
        constexpr std::string_view k_FrontSnapshotFlag{ "--front-snapshot=" };
        constexpr std::string_view k_ChecksFlag{ "--checks=" };
        constexpr std::string_view k_SubgroupCapFlag{ "--subgroup-cap=" };
        const std::span<const planet::NamedCheck> allChecks = planet::AllChecks();
        CheckOptions options;

        for (const char* argument : arguments.subspan(1))
        {
            const std::string_view text{ argument };

            if (text.starts_with(k_FrontSnapshotFlag))
            {
                options.FrontSnapshot = text.substr(k_FrontSnapshotFlag.size());
            }
            else if (text.starts_with(k_ChecksFlag))
            {
                std::string_view list = text.substr(k_ChecksFlag.size());

                while (!list.empty())
                {
                    const size_t comma = list.find(',');
                    const std::string_view name = list.substr(0u, comma);
                    const auto found = std::ranges::find(allChecks, name, &planet::NamedCheck::Name);

                    if (found == allChecks.end())
                    {
                        std::println(stderr, "unknown check '{}' (valid: healpix,collide,plumes,front-jfa)", name);
                        return std::nullopt;
                    }

                    options.Checks.push_back(*found);
                    list.remove_prefix(comma == std::string_view::npos ? list.size() : comma + 1u);
                }
            }
            else if (text.starts_with(k_SubgroupCapFlag))
            {
                const std::string_view valueText = text.substr(k_SubgroupCapFlag.size());

                if (valueText == "0")
                {
                    options.SubgroupCap = 0u;
                }
                else if (valueText == "1")
                {
                    options.SubgroupCap = 1u;
                }
                else
                {
                    std::println(stderr, "invalid --subgroup-cap='{}' (valid: 0, 1)", valueText);
                    return std::nullopt;
                }
            }
            else if (text == "--help" || text == "-h")
            {
                std::println("usage: PlanetGenCheck [--checks=healpix,collide,plumes,front-jfa] [--front-snapshot=<dir>] [--subgroup-cap=0|1]");
                return std::nullopt;
            }
        }

        return options;
    }
}
