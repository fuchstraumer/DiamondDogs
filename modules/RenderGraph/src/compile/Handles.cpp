#include "compile/Handles.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomFormats.hpp"
#include "Records.hpp"
#include "RhiFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>

namespace loom::compile
{

namespace
{

    // An image that a pass reaches through a handle
    struct HandleUse
    {
        int32_t Pass{ -1 };
        int32_t Row{ -1 };
        rhi::ImageLayout Layout{ rhi::ImageLayout::Undefined };     // the layout that the image has in the pass
        bool Storage{ false };
        std::string_view Binding;
        std::source_location Where;
    };

    std::string_view LayoutName(rhi::ImageLayout layout);

    void CheckHandle(const CompiledData& data, const HandleUse& use, DiagnosticSink& sink);

    void ReportHandle(const CompiledData& data, const HandleUse& use, std::string_view field_name, std::string_view expected,
                      std::string_view actual, DiagnosticSink& sink);

}

void CheckHandles(const CompiledData& data, std::span<const SlotSource> sources, DiagnosticSink& sink)
{
    for (int32_t passIndex = 0; passIndex < static_cast<int32_t>(data.Passes.size()); ++passIndex)
    {
        const FrozenPass& pass = data.Frozen.Passes[passIndex];
        const BoundPass& bound = data.BoundPasses[passIndex];

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            const BindingSlot& slot = data.Slots[slotIndex];
            const bool handle = slot.Form == lodestone::PlacementKind::Handle && slot.Resource.IsValid();

            if (!handle || !IsImageRow(data, slot.Resource.Value))
            {
                continue;
            }

            // a slot with a resource has a bind
            const FrozenBind& bind = pass.Binds[sources[slotIndex].Bind];

            const HandleUse use
            {
                .Pass = passIndex,
                .Row = slot.Resource.Value,
                .Layout = data.SlotLayouts[slotIndex],
                .Storage = slot.Kind == lodestone::BindingKind::StorageTexture,
                .Binding = bind.BindingName,
                .Where = bind.Where,
            };

            CheckHandle(data, use, sink);
        }

        // a Record pass's Uses are for its callback, which writes its own descriptors
        if (pass.Kind == PassKind::Record)
        {
            continue;
        }

        for (const FrozenUse& read : pass.Uses)
        {
            const PassUse* const merged = FindUse(data, passIndex, read.Resource.Value);

            const HandleUse use
            {
                .Pass = passIndex,
                .Row = read.Resource.Value,
                .Layout = merged->Layout,
                .Where = read.Where,
            };

            CheckHandle(data, use, sink);
        }
    }
}

namespace
{

    std::string_view LayoutName(rhi::ImageLayout layout)
    {
        switch (layout)
        {
        case rhi::ImageLayout::General:
            return "General";
        case rhi::ImageLayout::ReadOnly:
            return "ReadOnly";
        case rhi::ImageLayout::DepthAttachment:
            return "DepthAttachment";
        case rhi::ImageLayout::ColorAttachment:
            return "ColorAttachment";
        default:
            break;
        }

        return "another layout";
    }

    void CheckHandle(const CompiledData& data, const HandleUse& use, DiagnosticSink& sink)
    {
        const rhi::ImageLayout stated = use.Storage ? rhi::ImageLayout::General : rhi::ImageLayout::ReadOnly;

        if (use.Layout != stated)
        {
            ReportHandle(data, use, "Layout", LayoutName(stated), LayoutName(use.Layout), sink);
        }

        // the image's own view covers both aspects, and no descriptor can name such a view
        const lodestone::TextureFormat format = ImageFormatOf(data.Frozen, data.Frozen.Resources[use.Row]);

        if (format == lodestone::TextureFormat::Depth24PlusStencil8)
        {
            ReportHandle(data, use, "Format", "a format with one aspect", TextureFormatName(format), sink);
        }
    }

    void ReportHandle(const CompiledData& data, const HandleUse& use, std::string_view field_name, std::string_view expected,
                      std::string_view actual, DiagnosticSink& sink)
    {
        const Diagnostic diag
        {
            .Code = DiagnosticCode::LM605,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM605),
            .Where = use.Where,
            .Pass = data.Frozen.Passes[use.Pass].Key,
            .Resource = data.Frozen.Resources[use.Row].Key,
            .Binding = use.Binding,
            .Expected = DiagnosticValue{ .FieldName = field_name, .Kind = DiagnosticValueKind::Text, .Text = expected },
            .Actual = DiagnosticValue{ .FieldName = field_name, .Kind = DiagnosticValueKind::Text, .Text = actual },
        };

        sink.Report(diag);
    }

}

}
