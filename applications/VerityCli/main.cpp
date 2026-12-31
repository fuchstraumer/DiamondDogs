#include "ToolRegistry.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
#include "io/TextFile.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/AssetMerge.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "verity/tools/VerityTools.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using Json = nlohmann::json;

constexpr std::string_view k_ProjectFileName{ "vy.project.json" };
constexpr std::string_view k_GitAttributesName{ ".gitattributes" };
constexpr std::string_view k_IndexRelativePath{ ".vy/index.sqlite" };

std::atomic<bool> g_HostStopRequested{ false };

void OnHostSignal(int signal_value) noexcept
{
    static_cast<void>(signal_value);
    g_HostStopRequested.store(true, std::memory_order_release);
}

bool EndsWithVyJson(std::string_view text) noexcept
{
    constexpr std::string_view k_Suffix{ ".vy.json" };
    return text.size() >= k_Suffix.size() && text.substr(text.size() - k_Suffix.size()) == k_Suffix;
}

bool IsSixHexDigits(std::string_view text) noexcept
{
    if (text.size() != 6u)
    {
        return false;
    }

    for (const char ch : text)
    {
        const bool isHex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');

        if (!isHex)
        {
            return false;
        }
    }

    return true;
}

std::string NormalizeSlashes(const std::filesystem::path& path)
{
    std::string text = path.generic_string();
    std::ranges::replace(text, '\\', '/');
    return text;
}

std::string ComputeLogicalPath(std::string_view relative_path)
{
    std::string_view stem = relative_path;

    if (EndsWithVyJson(stem))
    {
        stem.remove_suffix(8u);
    }

    const size_t lastSlash = stem.rfind('/');
    const std::string_view dir = lastSlash == std::string_view::npos ? std::string_view{} : stem.substr(0u, lastSlash);
    const std::string_view fileName =
        lastSlash == std::string_view::npos ? stem : stem.substr(lastSlash + 1u);

    const size_t lastDot = fileName.rfind('.');

    if (lastDot != std::string_view::npos && lastDot > 0u)
    {
        const std::string_view beforeType = fileName.substr(0u, lastDot);
        const size_t hexDot = beforeType.rfind('.');

        if (hexDot != std::string_view::npos && hexDot > 0u && IsSixHexDigits(beforeType.substr(hexDot + 1u)))
        {
            const std::string_view slug = beforeType.substr(0u, hexDot);
            return dir.empty() ? std::string{ slug } : std::string{ dir } + "/" + std::string{ slug };
        }
    }

    return std::string{ stem };
}

std::vector<std::filesystem::path> CollectAssetFiles(const std::filesystem::path& assets_root)
{
    std::vector<std::filesystem::path> files;
    std::error_code existsEc;

    if (!std::filesystem::is_directory(assets_root, existsEc) || existsEc)
    {
        return files;
    }

    std::error_code iterEc;
    std::filesystem::recursive_directory_iterator iter{
        assets_root,
        std::filesystem::directory_options::skip_permission_denied,
        iterEc,
    };
    const std::filesystem::recursive_directory_iterator end;

    while (!iterEc && iter != end)
    {
        std::error_code fileEc;

        if (iter->is_regular_file(fileEc) && !fileEc)
        {
            const std::string name = iter->path().filename().string();

            if (EndsWithVyJson(name))
            {
                files.push_back(iter->path());
            }
        }

        iter.increment(iterEc);
    }

    std::ranges::sort(files, [](const std::filesystem::path& left, const std::filesystem::path& right)
    {
        return NormalizeSlashes(left) < NormalizeSlashes(right);
    });
    return files;
}

std::string SeverityLabel(vy::DiagnosticSeverity severity) noexcept
{
    return severity == vy::DiagnosticSeverity::Error ? "ERROR" : "WARNING";
}

void PrintDiagnostic(const vy::VerityDiagnostic& diagnostic, std::string_view fallback_path)
{
    const std::string_view path = diagnostic.Path.empty() ? fallback_path : std::string_view{ diagnostic.Path };
    std::cerr << SeverityLabel(diagnostic.Severity) << " " << vy::ToString(diagnostic.Code);

    if (!path.empty())
    {
        std::cerr << " [" << path << "]";
    }

    std::cerr << ": " << diagnostic.Message << "\n";
}

void PrintUsage()
{
    std::cerr << "Usage:\n"
              << "  vy init <dir>\n"
              << "  vy check [dir]\n"
              << "  vy merge <base> <ours> <theirs> [output]\n"
              << "  vy rebuild [dir]\n"
              << "  vy adopt <source_file> --project <dir> [--path <logical_path>]\n"
              << "  vy query <dir> search <text> [--tag <tag>...]\n"
              << "  vy query <dir> uses <uuid> [--links]\n"
              << "  vy query <dir> needs <uuid> [--links]\n"
              << "  vy query <dir> orphans\n"
              << "  vy query <dir> problems\n"
              << "  vy host <dir> --tool-port=<port> [--allow-readonly]\n";
}

bool InitRegistry(vy::TypeRegistry& registry)
{
    const vy::RegisterResult result = vy::RegisterBuiltinAssetTypes(registry);

    if (!result.Succeeded())
    {
        std::cerr << "ERROR " << vy::ToString(result.Code) << ": " << result.Message << "\n";
        return false;
    }

    registry.Freeze();
    return true;
}

int32_t RunInit(std::span<const std::string_view> args)
{
    if (args.size() != 1u)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path root{ args[0] };
    std::error_code ec;
    std::filesystem::create_directories(root / "assets", ec);

    if (!ec)
    {
        std::filesystem::create_directories(root / "blobs", ec);
    }

    if (!ec)
    {
        std::filesystem::create_directories(root / ".vy", ec);
    }

    if (ec)
    {
        std::cerr << "ERROR: Failed to create project directories: " << ec.message() << "\n";
        return 1;
    }

    const std::filesystem::path projectFile = root / k_ProjectFileName;

    if (!std::filesystem::exists(projectFile))
    {
        const vy::AssetId projectId = vy::GenerateAssetId();
        Json project = Json::object();
        project["vy"] = 1;
        project["id"] = projectId.ToUuidString();
        project["name"] = root.filename().empty() ? std::string{ "project" } : root.filename().string();
        const std::string text = project.dump(4) + "\n";

        if (!foundation::io::ReplaceTextFile(projectFile, text))
        {
            std::cerr << "ERROR: Failed to write " << projectFile.string() << "\n";
            return 1;
        }
    }

    const std::filesystem::path gitAttributes = root / k_GitAttributesName;
    constexpr std::string_view k_MergeLine{ "*.vy.json merge=vy\n" };
    std::string attributesText;

    if (const std::optional<std::string> existing = foundation::io::ReadTextFile(gitAttributes))
    {
        attributesText = *existing;
    }

    if (attributesText.find("*.vy.json merge=vy") == std::string::npos)
    {
        if (!attributesText.empty() && attributesText.back() != '\n')
        {
            attributesText.push_back('\n');
        }

        attributesText.append(k_MergeLine);

        if (!foundation::io::ReplaceTextFile(gitAttributes, attributesText))
        {
            std::cerr << "ERROR: Failed to write " << gitAttributes.string() << "\n";
            return 1;
        }
    }

    std::cout << "Initialized Verity project at " << NormalizeSlashes(root) << "\n";
    return 0;
}

int32_t RunCheck(std::span<const std::string_view> args)
{
    if (args.size() > 1u)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path root = args.empty() ? std::filesystem::path{ "." } : std::filesystem::path{ args[0] };
    const std::filesystem::path assetsRoot = root / "assets";
    const vy::BlobStore blobStore{ root / "blobs" };

    vy::TypeRegistry registry;

    if (!InitRegistry(registry))
    {
        return 1;
    }

    const std::vector<std::filesystem::path> files = CollectAssetFiles(assetsRoot);
    std::vector<vy::ProjectAssetEntry> entries;
    entries.reserve(files.size());
    int32_t errorCount = 0;

    for (const std::filesystem::path& file : files)
    {
        std::error_code relEc;
        const std::filesystem::path rel = std::filesystem::relative(file, assetsRoot, relEc);
        const std::string normalizedRel = relEc ? NormalizeSlashes(file.filename()) : NormalizeSlashes(rel);
        const std::string diskPath = NormalizeSlashes(file);
        const std::optional<std::string> text = foundation::io::ReadTextFile(file);

        if (!text.has_value())
        {
            std::cerr << "ERROR BlobIoError [" << diskPath << "]: Failed to read file.\n";
            ++errorCount;
            continue;
        }

        vy::AssetReadResult read = vy::ReadAssetDocument(*text, registry);

        for (const vy::VerityDiagnostic& diagnostic : read.Diagnostics)
        {
            PrintDiagnostic(diagnostic, diskPath);

            if (diagnostic.Severity == vy::DiagnosticSeverity::Error)
            {
                ++errorCount;
            }
        }

        if (!read.Succeeded())
        {
            if (read.Diagnostics.empty())
            {
                std::cerr << "ERROR " << vy::ToString(read.Code) << " [" << diskPath << "]: Failed to read asset.\n";
                ++errorCount;
            }

            continue;
        }

        // Run typed field validation when the type has a compiled TypeInfo table.
        const vy::RegisteredType* registered = registry.FindByName(read.Document.Header.Type);

        if (registered != nullptr && !read.Document.ReadOnly && registered->TypeInfo != nullptr
            && registered->CreateValue != nullptr)
        {
            void* value = registered->CreateValue();
            std::vector<vy::AssetRefRecord> refs;
            std::vector<vy::BlobRef> blobs;
            std::vector<vy::VerityDiagnostic> typeDiags;
            const vy::VerityCode decoded = vy::DecodeTypedDataErased(*registered->TypeInfo,
                                                                     value,
                                                                     read.Document.DataJson,
                                                                     refs,
                                                                     blobs,
                                                                     typeDiags);

            if (decoded == vy::VerityCode::Success)
            {
                vy::ValidateRegisteredValue(*registered, value, typeDiags);
            }

            registered->DestroyValue(value);

            for (const vy::VerityDiagnostic& diagnostic : typeDiags)
            {
                PrintDiagnostic(diagnostic, diskPath);

                if (diagnostic.Severity == vy::DiagnosticSeverity::Error)
                {
                    ++errorCount;
                }
            }
        }

        entries.push_back(vy::ProjectAssetEntry
        {
            .LogicalPath = ComputeLogicalPath(normalizedRel),
            .DiskPath = diskPath,
            .Document = std::move(read.Document),
            .Refs = std::move(read.Refs),
            .Blobs = std::move(read.Blobs),
        });
    }

    const vy::ValidationResult validation = vy::ValidateProject(entries, registry, &blobStore);

    for (const vy::VerityDiagnostic& diagnostic : validation.Diagnostics)
    {
        PrintDiagnostic(diagnostic, {});

        if (diagnostic.Severity == vy::DiagnosticSeverity::Error)
        {
            ++errorCount;
        }
    }

    std::cout << "Checked " << entries.size() << " assets, " << errorCount << " errors\n";
    return errorCount == 0 ? 0 : 1;
}

int32_t RunMerge(std::span<const std::string_view> args)
{
    if (args.size() != 3u && args.size() != 4u)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path basePath{ args[0] };
    const std::filesystem::path oursPath{ args[1] };
    const std::filesystem::path theirsPath{ args[2] };
    const std::filesystem::path outputPath = args.size() == 4u ? std::filesystem::path{ args[3] } : oursPath;

    const std::optional<std::string> baseText = foundation::io::ReadTextFile(basePath);
    const std::optional<std::string> oursText = foundation::io::ReadTextFile(oursPath);
    const std::optional<std::string> theirsText = foundation::io::ReadTextFile(theirsPath);

    if (!baseText.has_value() || !oursText.has_value() || !theirsText.has_value())
    {
        std::cerr << "ERROR: Failed to read one or more merge input files.\n";
        return 2;
    }

    const vy::MergeResult result = vy::MergeAssetJson(*baseText, *oursText, *theirsText);

    if (result.Status == vy::MergeStatus::Error)
    {
        for (const vy::VerityDiagnostic& diagnostic : result.Diagnostics)
        {
            PrintDiagnostic(diagnostic, {});
        }

        return 2;
    }

    if (!foundation::io::ReplaceTextFile(outputPath, result.MergedJson))
    {
        std::cerr << "ERROR: Failed to write merged output to " << outputPath.string() << "\n";
        return 2;
    }

    if (result.Status == vy::MergeStatus::Conflict)
    {
        for (const vy::MergeConflict& conflict : result.Conflicts)
        {
            std::cerr << "CONFLICT " << conflict.FieldPath << "\n";
        }

        return 1;
    }

    return 0;
}

int32_t RunRebuild(std::span<const std::string_view> args)
{
    if (args.size() > 1u)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path root = args.empty() ? std::filesystem::path{ "." } : std::filesystem::path{ args[0] };
    vy::TypeRegistry registry;

    if (!InitRegistry(registry))
    {
        return 1;
    }

    vy::AssetIndex index;
    const vy::IndexResult openResult = index.Open(root / k_IndexRelativePath);

    if (!openResult.Succeeded())
    {
        std::cerr << "ERROR: " << openResult.Message << "\n";
        return 1;
    }

    const vy::IndexResult rebuildResult = index.Rebuild(root, registry);

    if (!rebuildResult.Succeeded())
    {
        std::cerr << "ERROR: " << rebuildResult.Message << "\n";
        return 1;
    }

    const std::vector<vy::IndexedAsset> assets = index.ListAllAssets();
    const std::vector<vy::BlobRef> orphans = index.OrphanBlobs();
    const std::vector<vy::IndexedProblem> problems = index.Problems();

    std::cout << "Rebuilt index: " << assets.size() << " assets, " << orphans.size() << " orphan blobs, "
              << problems.size() << " problems\n";
    return 0;
}

int32_t RunAdopt(std::span<const std::string_view> args)
{
    if (args.empty())
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path sourcePath{ args[0] };
    std::filesystem::path projectRoot;
    std::string logicalPath;

    for (size_t index = 1u; index < args.size(); ++index)
    {
        const std::string_view token = args[index];

        if (token == "--project" && index + 1u < args.size())
        {
            projectRoot = std::filesystem::path{ args[++index] };
        }
        else if (token == "--path" && index + 1u < args.size())
        {
            logicalPath = std::string{ args[++index] };
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    if (projectRoot.empty())
    {
        std::cerr << "ERROR: --project <dir> is required.\n";
        return 2;
    }

    vy::TypeRegistry registry;

    if (!InitRegistry(registry))
    {
        return 1;
    }

    const vy::AdoptResult adopted = vy::AdoptLegacyFile(sourcePath, projectRoot, logicalPath, registry);

    if (!adopted.Succeeded())
    {
        for (const vy::VerityDiagnostic& diagnostic : adopted.Diagnostics)
        {
            PrintDiagnostic(diagnostic, sourcePath.string());
        }

        return 1;
    }

    std::cout << adopted.Id.ToUuidString() << " " << NormalizeSlashes(adopted.OutputPath) << "\n";
    return 0;
}

int32_t RunQuery(std::span<const std::string_view> args)
{
    if (args.size() < 2u)
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path root{ args[0] };
    const std::string_view subcommand = args[1];

    vy::AssetIndex index;
    const vy::IndexResult openResult = index.Open(root / k_IndexRelativePath);

    if (!openResult.Succeeded())
    {
        std::cerr << "ERROR: " << openResult.Message << "\n";
        return 1;
    }

    if (subcommand == "search")
    {
        std::string_view textQuery;
        std::vector<std::string_view> tags;

        if (args.size() >= 3u && args[2] != "--tag")
        {
            textQuery = args[2];
        }

        const size_t startIndex = (args.size() >= 3u && args[2] != "--tag") ? 3u : 2u;

        for (size_t i = startIndex; i < args.size(); ++i)
        {
            if (args[i] == "--tag" && i + 1u < args.size())
            {
                tags.push_back(args[++i]);
            }
            else
            {
                PrintUsage();
                return 2;
            }
        }

        const std::vector<vy::IndexedAsset> matches = index.Search(textQuery, tags);

        for (const vy::IndexedAsset& asset : matches)
        {
            std::cout << asset.Id.ToUuidString() << "\t" << asset.Type << "\t" << asset.Path << "\t" << asset.Name
                      << "\n";
        }

        return 0;
    }

    if (subcommand == "uses" || subcommand == "needs")
    {
        if (args.size() < 3u || args.size() > 4u)
        {
            PrintUsage();
            return 2;
        }

        const std::optional<vy::AssetId> id = vy::ParseAssetId(args[2]);

        if (!id.has_value())
        {
            std::cerr << "ERROR: Invalid UUID '" << args[2] << "'.\n";
            return 2;
        }

        bool includeLinks = false;

        if (args.size() == 4u)
        {
            if (args[3] == "--links")
            {
                includeLinks = true;
            }
            else
            {
                PrintUsage();
                return 2;
            }
        }

        const std::vector<vy::IndexedDependency> deps =
            subcommand == "uses" ? index.WhatUses(*id, includeLinks) : index.WhatNeeds(*id, includeLinks);

        for (const vy::IndexedDependency& dep : deps)
        {
            std::cout << dep.Depth << "\t" << dep.Id.ToUuidString() << "\t" << dep.Type << "\t" << dep.Path << "\n";
        }

        return 0;
    }

    if (subcommand == "orphans")
    {
        const std::vector<vy::BlobRef> orphans = index.OrphanBlobs();

        for (const vy::BlobRef& blob : orphans)
        {
            std::cout << blob.Digest.ToHex() << "\t" << blob.SizeBytes << "\n";
        }

        return 0;
    }

    if (subcommand == "problems")
    {
        const std::vector<vy::IndexedProblem> problems = index.Problems();

        for (const vy::IndexedProblem& problem : problems)
        {
            std::cout << SeverityLabel(problem.Severity) << "\t" << problem.Code << "\t" << problem.DiskPath << "\t"
                      << problem.FieldPath << "\t" << problem.Message << "\n";
        }

        return 0;
    }

    PrintUsage();
    return 2;
}

int32_t RunHost(std::span<const std::string_view> args)
{
    if (args.empty())
    {
        PrintUsage();
        return 2;
    }

    const std::filesystem::path root{ args[0] };
    int32_t toolPort = -1;
    bool allowReadOnly = false;

    for (size_t i = 1u; i < args.size(); ++i)
    {
        const std::string_view token = args[i];

        if (token.starts_with("--tool-port="))
        {
            const std::string_view portText = token.substr(12u);
            const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), toolPort);

            if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size())
            {
                std::cerr << "ERROR: Invalid --tool-port value '" << portText << "'.\n";
                return 2;
            }
        }
        else if (token == "--tool-port" && i + 1u < args.size())
        {
            const std::string_view portText = args[++i];
            const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), toolPort);

            if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size())
            {
                std::cerr << "ERROR: Invalid --tool-port value '" << portText << "'.\n";
                return 2;
            }
        }
        else if (token == "--allow-readonly")
        {
            allowReadOnly = true;
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    if (toolPort < 0 || toolPort > 65535)
    {
        std::cerr << "ERROR: --tool-port=<0..65535> is required.\n";
        return 2;
    }

    vy::TypeRegistry typeRegistry;

    if (!InitRegistry(typeRegistry))
    {
        return 1;
    }

    vy::HostOptions options{};
    options.AllowReadOnlyFallback = allowReadOnly;

    vy::VerityHost host;
    const vy::HostOpenResult opened = host.Open(root, typeRegistry, options);

    if (!opened.Succeeded())
    {
        std::cerr << "ERROR " << vy::ToString(opened.Code) << ": Failed to open host at "
                  << NormalizeSlashes(root) << "\n";

        for (const vy::VerityDiagnostic& diagnostic : opened.Diagnostics)
        {
            PrintDiagnostic(diagnostic, {});
        }

        return 1;
    }

    agent::ToolRegistry toolRegistry;
    vy::tools::VerityToolSet tools{ host };
    const agent::ToolResultCode regCode = tools.RegisterAll(toolRegistry);

    if (regCode != agent::ToolResultCode::Success)
    {
        std::cerr << "ERROR: Failed to register Verity tools: " << agent::ToString(regCode) << "\n";
        host.Close();
        return 1;
    }

    toolRegistry.Freeze();

    agent::ToolServer server;
    const agent::ToolServerResult startRes = server.Start(toolPort);

    if (startRes != agent::ToolServerResult::Success)
    {
        std::cerr << "ERROR: Failed to start tool server: " << agent::ToString(startRes) << "\n";
        host.Close();
        return 1;
    }

    g_HostStopRequested.store(false, std::memory_order_release);
    std::signal(SIGINT, OnHostSignal);
    std::signal(SIGTERM, OnHostSignal);

    std::thread stdinWatcher{ []()
    {
        char ch = 0;

        while (std::cin.get(ch))
        {
        }

        g_HostStopRequested.store(true, std::memory_order_release);
    } };
    stdinWatcher.detach();

    std::cout << "Listening on 127.0.0.1:" << server.Port() << "\n" << std::flush;

    while (!g_HostStopRequested.load(std::memory_order_acquire))
    {
        server.Pump(toolRegistry, 32);
        tools.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
    }

    server.Stop();
    tools.Pump();
    host.FlushAll();
    host.Close();
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        PrintUsage();
        return 2;
    }

    std::vector<std::string_view> args;
    args.reserve(static_cast<size_t>(argc - 2));

    for (int i = 2; i < argc; ++i)
    {
        args.emplace_back(argv[i]);
    }

    const std::string_view command{ argv[1] };

    if (command == "init")
    {
        return RunInit(args);
    }

    if (command == "check")
    {
        return RunCheck(args);
    }

    if (command == "merge")
    {
        return RunMerge(args);
    }

    if (command == "rebuild")
    {
        return RunRebuild(args);
    }

    if (command == "adopt")
    {
        return RunAdopt(args);
    }

    if (command == "query")
    {
        return RunQuery(args);
    }

    if (command == "host")
    {
        return RunHost(args);
    }

    PrintUsage();
    return 2;
}
