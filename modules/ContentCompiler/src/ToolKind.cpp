#include "ToolKind.hpp"
#include "ContentDiagnostic.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "ToolTable.hpp"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <utility>

static_assert(cc::Kind<cc::ToolKind>);

namespace
{
    // An untagged output of another kind can reach a tool slot, so the bytes start with this text.
    constexpr std::string_view k_Magic{ "cc.Tool\n" };
}

namespace cc
{
    foundation::Task<KindResult> ToolKind::Run(const Params& params, Inputs, Context& context)
    {
        const foundation::content::BlobKey tool{ .Low = params.FilesLow, .High = params.FilesHigh };

        if (context.Tools() == nullptr || context.Tools()->FindProgram(tool) == nullptr)
        {
            context.Report(Diagnostic
            {
                .Level = Severity::Error,
                .Code = DiagnosticCode::ToolNotReadable,
                .Message = std::format("cc.Tool: the executor has no tool with the key {}",
                                       foundation::content::ToHex(tool)),
            });

            co_return KindResult{ .Status = KindStatus::Failed };
        }

        const std::array<uint64_t, 2> key{ params.FilesHigh, params.FilesLow };
        Artifact artifact;
        artifact.Kind = ArtifactKind::CpuBytes;
        std::ranges::copy(std::as_bytes(std::span{ k_Magic }), std::back_inserter(artifact.Bytes));
        std::ranges::copy(std::as_bytes(std::span{ key }), std::back_inserter(artifact.Bytes));
        context.SetOutput(0, std::move(artifact));

        co_return KindResult{ .Status = KindStatus::Succeeded };
    }

    AuthoredNode MakeToolNode(const foundation::content::BlobKey& tool)
    {
        const ToolParams params{ .FilesHigh = tool.High, .FilesLow = tool.Low };

        return AuthoredNode{ .KindName = std::string{ ToolKind::Name }, .Params = ParamsBox::Make(params) };
    }

    std::optional<foundation::content::BlobKey> ReadToolArtifact(const Artifact& artifact)
    {
        const std::span<const std::byte> bytes = artifact.ReadBytes();
        const std::span<const std::byte> magic = std::as_bytes(std::span{ k_Magic });
        std::array<uint64_t, 2> key{};

        if (bytes.size() != magic.size() + sizeof(key) || !std::ranges::equal(bytes.first(magic.size()), magic))
        {
            return std::nullopt;
        }

        std::memcpy(key.data(), bytes.data() + magic.size(), sizeof(key));

        return foundation::content::BlobKey{ .Low = key[1], .High = key[0] };
    }
}
