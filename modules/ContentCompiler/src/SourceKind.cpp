#include "SourceKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "SourceTable.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include <format>
#include <string>
#include <utility>

static_assert(cc::Kind<cc::SourceKind>);

namespace cc
{
    foundation::Task<KindResult> SourceKind::Run(const Params& params, Inputs, Context& context)
    {
        const foundation::content::BlobKey contents{ .Low = params.ContentsLow, .High = params.ContentsHigh };
        const SourceTable* sources = context.Sources();
        const SourceBytes* source = sources == nullptr ? nullptr : sources->Find(contents);

        if (source == nullptr)
        {
            context.Report(Diagnostic
            {
                .Level = Severity::Error,
                .Code = DiagnosticCode::SourceFileNotReadable,
                .Message = std::format("cc.Source: the executor has no source file with the contents {}",
                                       foundation::content::ToHex(contents)),
            });

            co_return KindResult{ .Status = KindStatus::Failed };
        }

        Artifact artifact;
        artifact.Kind = ArtifactKind::CpuBytes;
        artifact.Mapped = source->Bytes;
        artifact.MappedOwner = source->Owner;
        context.SetOutput(0, std::move(artifact));

        co_return KindResult{ .Status = KindStatus::Succeeded };
    }

    AuthoredNode MakeSourceNode(const foundation::content::BlobKey& contents)
    {
        const SourceParams params{ .ContentsHigh = contents.High, .ContentsLow = contents.Low };

        return AuthoredNode{ .KindName = std::string{ SourceKind::Name }, .Params = ParamsBox::Make(params) };
    }
}
