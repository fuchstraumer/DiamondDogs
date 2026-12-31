#include "AssetKind.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/JsonDecode.hpp"
#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <span>

static_assert(cc::Kind<cc::AssetKind>);

namespace
{
    // The artifact is the type name, this character, then the JSON.
    constexpr char k_EndOfType = '\n';

    [[nodiscard]] cc::Diagnostic MakeProblem(std::string field_path, std::string message);
}

namespace cc
{
    foundation::Task<KindResult> AssetKind::Run(const Params& params, Inputs, Context& context)
    {
        if (params.Type.empty() || params.Type.contains(k_EndOfType))
        {
            context.Report(MakeProblem({}, std::format("cc.Asset: \"{}\" is not the name of a type", params.Type)));

            co_return KindResult{ .Status = KindStatus::Failed };
        }

        Artifact artifact;
        artifact.Kind = ArtifactKind::CpuBytes;
        artifact.Bytes.reserve(params.Type.size() + 1 + params.Data.size());
        artifact.Bytes.append_range(std::as_bytes(std::span{ params.Type }));
        artifact.Bytes.push_back(static_cast<std::byte>(k_EndOfType));
        artifact.Bytes.append_range(std::as_bytes(std::span{ params.Data }));
        context.SetOutput(0, std::move(artifact));

        co_return KindResult{ .Status = KindStatus::Succeeded };
    }

    AuthoredNode MakeAssetNode(std::string_view type, std::string_view data_json)
    {
        AssetParams params{ .Type = std::string{ type }, .Data = std::string{ data_json } };

        return AuthoredNode{ .KindName = std::string{ AssetKind::Name }, .Params = ParamsBox::Make(std::move(params)) };
    }

    std::expected<AssetView, Diagnostic> ReadAssetArtifact(const Artifact& artifact)
    {
        const std::span<const std::byte> bytes = artifact.ReadBytes();
        const std::string_view text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        const size_t end = text.find(k_EndOfType);

        // another kind can connect an untagged output to the slot
        if (artifact.Kind != ArtifactKind::CpuBytes || end == std::string_view::npos || end == 0)
        {
            return std::unexpected(MakeProblem({}, "the input is not the output of a cc.Asset node"));
        }

        return AssetView{ .Type = text.substr(0, end), .Data = text.substr(end + 1) };
    }

    namespace detail
    {
        std::vector<Diagnostic> DecodeAssetErased(const foundation::reflect::TypeInfo& type,
                                                  void* value,
                                                  const Artifact& artifact)
        {
            const std::expected<AssetView, Diagnostic> asset = ReadAssetArtifact(artifact);

            if (!asset.has_value())
            {
                return { asset.error() };
            }

            if (asset->Type != type.Name)
            {
                return { MakeProblem({}, std::format("the asset is a \"{}\", and the kind reads a \"{}\"",
                                                     asset->Type, type.Name)) };
            }

            const foundation::content::DecodeResult decoded = foundation::content::DecodeJsonErased(
                type, value, asset->Data, foundation::content::k_StrictDecodeOptions);

            const auto toProblem = [type_name = asset->Type](const foundation::content::DecodeIssue& issue)
            {
                return MakeProblem(issue.Path, std::format("{} \"{}\": {}", type_name, issue.Path, issue.Message));
            };

            std::vector<Diagnostic> problems;
            problems.reserve(decoded.Errors.size() + decoded.Warnings.size());
            std::ranges::transform(decoded.Errors, std::back_inserter(problems), toProblem);
            std::ranges::transform(decoded.Warnings, std::back_inserter(problems), toProblem);

            return problems;
        }
    }
}

namespace
{
    cc::Diagnostic MakeProblem(std::string field_path, std::string message)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::AssetNotReadable,
            .FieldPath = std::move(field_path),
            .Message = std::move(message),
        };
    }
}
