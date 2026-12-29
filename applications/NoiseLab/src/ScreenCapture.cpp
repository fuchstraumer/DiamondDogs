#include "ScreenCapture.hpp"
#include "FrameCapture.hpp"
#include "FrameTarget.hpp"
#include "LabGraph.hpp"
#include "PlatformTypes.hpp"
#include "RecordContext.hpp"
#include "RhiFlags.hpp"
#include "Swapchain.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace noise_lab
{

namespace
{
    [[nodiscard]] capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept;
    [[nodiscard]] std::filesystem::path CaptureFolder();
}

ScreenCapture::ScreenCapture(ResourceContext& resources, const Swapchain& swapchain, std::string file_stem) :
    target{ &swapchain },
    stem{ std::move(file_stem) },
    writer{ resources, 1u, CaptureFolder(), 1u }
{
}

bool ScreenCapture::IsWanted() const noexcept
{
    return !stem.empty() && !isRecorded;
}

void ScreenCapture::Arm() noexcept
{
    isArmed = true;
}

void ScreenCapture::Record(loom::RecordContext& context)
{
    const std::optional<loom::AcquiredTarget> acquired =
        isArmed ? context.TargetOf(k_Screen) : std::nullopt;

    if (!acquired.has_value())
    {
        return;
    }

    isArmed = false;
    capture::CaptureSource source{};
    source.Image = acquired->Image;
    source.Width = static_cast<uint32_t>(acquired->Extent.Width);
    source.Height = static_cast<uint32_t>(acquired->Extent.Height);
    source.Format = target->ImageFormat();
    source.Encoding = CaptureEncodingOf(*target);
    source.CurrentLayout = rhi::ImageLayout::TransferSource;
    source.SrcStages = rhi::PipelineStage::Copy;
    source.SrcAccess = rhi::Access::None;
    source.FinalLayout = rhi::ImageLayout::TransferSource;
    source.DstStages = rhi::PipelineStage::Copy;
    source.DstAccess = rhi::Access::None;
    isRecorded = writer.RecordCopy(context.CommandBuffer(), 0u, source, stem);
}

bool ScreenCapture::Finish()
{
    writer.Flush();

    return stem.empty() || (isRecorded && writer.WrittenCount() == 1u);
}

namespace
{
    capture::CaptureEncoding CaptureEncodingOf(const Swapchain& swapchain) noexcept
    {
        switch (swapchain.ColorSpace())
        {
        case ColorSpace::Extended_sRGB_Linear:
            return capture::CaptureEncoding::LinearExtendedSRGB;
        case ColorSpace::HDR10_ST2084:
            return capture::CaptureEncoding::HDR10_PQ;
        default:
            return capture::CaptureEncoding::sRGB;
        }
    }

    std::filesystem::path CaptureFolder()
    {
        const std::filesystem::path folder{ "captures" };
        std::error_code error;
        std::filesystem::create_directories(folder, error);

        return folder;
    }
}

}
