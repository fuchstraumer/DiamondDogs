#include "LaunchStage.hpp"
#include "BootResult.hpp"
#include "BootTimings.hpp"
#include "ModuleDescriptor.hpp"
#include "ModuleSelection.hpp"
#include "nlohmann/json_fwd.hpp"
#include "utility/NearestNames.hpp"
#include <cstdint>
#include <filesystem>
#include <ios>
#include <nlohmann/json.hpp>
#include <array>
#include <format>
#include <fstream>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace
{
    using json = nlohmann::json;

    constexpr int32_t k_MaxSuggestions = 3;
    constexpr std::string_view k_ConfigFlag{ "--config=" };
    constexpr std::string_view k_ProfileFlag{ "--profile=" };
    constexpr std::string_view k_BootTimingsFlag{ "--boot-timings" };
    constexpr std::string_view k_ProfilesKey{ "Profiles" };

    [[nodiscard]] bootstrap::BootResult LaunchFailure(bootstrap::BootResultCode code,
                                                      std::string_view subject,
                                                      std::string_view source);
    // the value after `flag`, or a MalformedArgument failure when it is empty or the flag repeats
    [[nodiscard]] bootstrap::BootResult ReadFlagValue(std::string_view argument,
                                                      std::string_view flag,
                                                      std::string_view& value);
    [[nodiscard]] std::filesystem::path ExecutableDirectory();
    [[nodiscard]] bootstrap::BootResult ReadProfileNames(const json& document,
                                                         std::string_view profile_name,
                                                         std::vector<std::string>& profile_modules);
    [[nodiscard]] std::vector<std::string_view> ProfileNamesIn(const json& profiles);
    [[nodiscard]] bootstrap::BootResult ReadConfig(std::string_view config_argument,
                                                   bootstrap::ConfigDocument& config,
                                                   json& document);
    [[nodiscard]] bootstrap::BootResult SelectLaunchModules(
        std::span<const bootstrap::ModuleDescriptor> linked_modules,
        std::string_view profile_name,
        const bootstrap::ConfigDocument& config,
        const json& document,
        bootstrap::Stage last_stage,
        std::vector<const bootstrap::ModuleDescriptor*>& selected);
}

namespace bootstrap
{
    LaunchStage::LaunchStage() noexcept = default;

    LaunchStage::~LaunchStage() = default;

    BootResult LaunchStage::Start(std::span<char* const> arguments,
                                  std::span<const ModuleDescriptor> linked_modules,
                                  Stage last_stage)
    {
        timings.Clear();

        const ScopedBootSpan stageSpan(timings, Stage::Launch, BootSpanKind::Stage, ToString(Stage::Launch));

        this->arguments.assign(arguments.begin(), arguments.end());
        configArgument = std::string_view{};
        profileName = std::string_view{};
        config = ConfigDocument{};
        selected.clear();
        executableDirectory = ExecutableDirectory();
        lastStage = last_stage;
        bootTimingsRequested = false;

        BootResult result = readArguments();

        if (!result.Succeeded())
        {
            return result;
        }

        json document;

        result = ReadConfig(configArgument, config, document);

        if (!result.Succeeded())
        {
            return result;
        }

        return SelectLaunchModules(linked_modules, profileName, config, document, lastStage, selected);
    }

    std::span<const std::string_view> LaunchStage::Arguments() const noexcept
    {
        return arguments;
    }

    const ConfigDocument& LaunchStage::Config() const noexcept
    {
        return config;
    }

    std::string_view LaunchStage::ProfileName() const noexcept
    {
        return profileName;
    }

    std::span<const ModuleDescriptor* const> LaunchStage::Selected() const noexcept
    {
        return selected;
    }

    Stage LaunchStage::LastStage() const noexcept
    {
        return lastStage;
    }

    bool LaunchStage::BootTimingsRequested() const noexcept
    {
        return bootTimingsRequested;
    }

    std::filesystem::path LaunchStage::FindBeside(std::string_view file_name, std::string_view build_tree_path) const
    {
        const std::filesystem::path beside = executableDirectory / file_name;
        std::error_code error;

        if (!executableDirectory.empty() && std::filesystem::exists(beside, error))
        {
            return beside;
        }

        return std::filesystem::path{ build_tree_path };
    }

    BootTimings& LaunchStage::Timings() const noexcept
    {
        return timings;
    }

    BootResult LaunchStage::readArguments()
    {
        // the first argument is the executable path
        for (const std::string_view argument : arguments | std::views::drop(1))
        {
            BootResult result = SuccessIn(Stage::Launch);

            if (argument.starts_with(k_ConfigFlag))
            {
                result = ReadFlagValue(argument, k_ConfigFlag, configArgument);
            }
            else if (argument.starts_with(k_ProfileFlag))
            {
                result = ReadFlagValue(argument, k_ProfileFlag, profileName);
            }
            else if (argument == k_BootTimingsFlag)
            {
                bootTimingsRequested = true;
            }

            if (!result.Succeeded())
            {
                return result;
            }
        }

        return SuccessIn(Stage::Launch);
    }
}

namespace
{
    bootstrap::BootResult LaunchFailure(bootstrap::BootResultCode code, std::string_view subject, std::string_view source)
    {
        return bootstrap::BootResult
        {
            .Code = code,
            .FailedStage = bootstrap::Stage::Launch,
            .Subject = std::string{ subject },
            .Source = std::string{ source },
        };
    }

    bootstrap::BootResult ReadFlagValue(std::string_view argument, std::string_view flag, std::string_view& value)
    {
        const std::string_view flagValue = argument.substr(flag.size());

        if (flagValue.empty())
        {
            return LaunchFailure(bootstrap::BootResultCode::MalformedArgument, argument, "the value is empty");
        }

        if (!value.empty())
        {
            return LaunchFailure(bootstrap::BootResultCode::MalformedArgument, argument, "the flag repeats");
        }

        value = flagValue;
        return bootstrap::SuccessIn(bootstrap::Stage::Launch);
    }

    std::filesystem::path ExecutableDirectory()
    {
#ifdef _WIN32
        std::array<wchar_t, 32768> modulePath{};
        const DWORD length = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));

        if (length == 0u)
        {
            return std::filesystem::path{};
        }

        const std::wstring_view path{ modulePath.data(), length };

        return std::filesystem::path{ path }.parent_path();
#else
        return std::filesystem::path{};
#endif
    }

    bootstrap::BootResult ReadProfileNames(const json& document,
                                           std::string_view profile_name,
                                           std::vector<std::string>& profile_modules)
    {
        const auto profiles = document.find(k_ProfilesKey);

        if (profiles == document.end())
        {
            return LaunchFailure(bootstrap::BootResultCode::UnknownProfile, profile_name, "the config has no Profiles");
        }

        if (!profiles->is_object())
        {
            return LaunchFailure(bootstrap::BootResultCode::ConfigInvalid, k_ProfilesKey, "Profiles is not an object");
        }

        const auto profile = profiles->find(profile_name);

        if (profile == profiles->end())
        {
            const std::vector<std::string_view> profileNames = ProfileNamesIn(*profiles);
            bootstrap::BootResult failure = LaunchFailure(bootstrap::BootResultCode::UnknownProfile,
                                                          profile_name,
                                                          k_ProfilesKey);

            failure.Suggestions = foundation::NearestNames(profile_name, profileNames, k_MaxSuggestions);
            return failure;
        }

        const std::string profilePath = std::format("Profiles.{}", profile_name);

        if (!profile->is_array())
        {
            return LaunchFailure(bootstrap::BootResultCode::ConfigInvalid, profilePath, "the profile is not an array");
        }

        for (const json& entry : *profile)
        {
            if (!entry.is_string())
            {
                return LaunchFailure(bootstrap::BootResultCode::ConfigInvalid,
                                     profilePath,
                                     "a module name is not a string");
            }

            profile_modules.push_back(entry.get<std::string>());
        }

        return bootstrap::SuccessIn(bootstrap::Stage::Launch);
    }

    std::vector<std::string_view> ProfileNamesIn(const json& profiles)
    {
        std::vector<std::string_view> names;

        for (auto entry = profiles.begin(); entry != profiles.end(); ++entry)
        {
            names.emplace_back(entry.key());
        }

        return names;
    }

    bootstrap::BootResult ReadConfig(std::string_view config_argument,
                                     bootstrap::ConfigDocument& config,
                                     json& document)
    {
        if (config_argument.empty())
        {
            return bootstrap::SuccessIn(bootstrap::Stage::Launch);
        }

        config.Path = std::filesystem::path{ config_argument };

        std::ifstream file(config.Path, std::ios::binary);

        if (!file)
        {
            return LaunchFailure(bootstrap::BootResultCode::ConfigUnreadable,
                                 config.Path.string(),
                                 k_ConfigFlag);
        }

        std::ostringstream text;

        text << file.rdbuf();
        config.Text = std::move(text).str();

        document = json::parse(config.Text, nullptr, false);

        if (document.is_discarded() || !document.is_object())
        {
            return LaunchFailure(bootstrap::BootResultCode::ConfigInvalid,
                                 config.Path.string(),
                                 "not a JSON object");
        }

        return bootstrap::SuccessIn(bootstrap::Stage::Launch);
    }

    bootstrap::BootResult SelectLaunchModules(
        std::span<const bootstrap::ModuleDescriptor> linked_modules,
        std::string_view profile_name,
        const bootstrap::ConfigDocument& config,
        const json& document,
        bootstrap::Stage last_stage,
        std::vector<const bootstrap::ModuleDescriptor*>& selected)
    {
        bootstrap::BootResult result = CheckLinkedModules(linked_modules);

        if (!result.Succeeded())
        {
            return result;
        }

        if (profile_name.empty())
        {
            const std::vector<std::string_view> everyName =
                linked_modules |
                std::views::transform(&bootstrap::ModuleDescriptor::Name) |
                std::ranges::to<std::vector<std::string_view>>();

            return SelectModules(linked_modules, everyName, "every linked module", last_stage, selected);
        }

        if (config.Path.empty())
        {
            return LaunchFailure(
                bootstrap::BootResultCode::ProfileWithoutConfig,
                profile_name,
                k_ProfileFlag);
        }

        std::vector<std::string> profileModules;

        result = ReadProfileNames(document, profile_name, profileModules);

        if (!result.Succeeded())
        {
            return result;
        }

        const std::vector<std::string_view> wantedNames = profileModules |
                                                          std::ranges::to<std::vector<std::string_view>>();
        const std::string wantedSource = std::format("profile {}", profile_name);

        return SelectModules(linked_modules, wantedNames, wantedSource, last_stage, selected);
    }
}
