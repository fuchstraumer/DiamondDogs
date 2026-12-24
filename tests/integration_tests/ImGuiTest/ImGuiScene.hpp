#pragma once
#ifndef DIAMOND_DOGS_IMGUI_TEST_SCENE_HPP
#define DIAMOND_DOGS_IMGUI_TEST_SCENE_HPP
#include "VulkanScene.hpp"
#include <cstdint>
#include <memory>
#include <vector>

namespace rhi
{
    class CommandPool;
}

class ImGuiModule;
class ResourceContext;

namespace capture
{
    class FrameCapture;
}

/** Clears the swapchain image and draws the Dear ImGui demo window over it, through ImGuiModule. */
class ImGuiScene : public VulkanScene
{
public:
    // capture_frame: the frame to write to imgui_official.png, or -1 for no capture
    ImGuiScene(rhi::RhiSystem* rhiSystem, PlatformWindowSystem* platformSystem, ResourceContext& resources, int32_t capture_frame,
               bool stress);
    ~ImGuiScene();

    void Initialize(void* user_data) final;
    void Destroy() final;
    // after Destroy: true when the capture frame was written
    [[nodiscard]] bool CaptureWritten() const noexcept;

protected:
    void update() final;
    void recordCommands() final;
    void draw() final;

    std::vector<std::unique_ptr<rhi::CommandPool>> commandPools;
    std::unique_ptr<ImGuiModule> imgui;
    ResourceContext& resources;
    std::unique_ptr<capture::FrameCapture> frameCapture;
    int32_t captureFrame{ -1 };
    bool stressUi{ false };
    int32_t recordedFrames{ 0 };
    bool captureWritten{ false };
    bool setup{ false };
};

#endif // !DIAMOND_DOGS_IMGUI_TEST_SCENE_HPP
