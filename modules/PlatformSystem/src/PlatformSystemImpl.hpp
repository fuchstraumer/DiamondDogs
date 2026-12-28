#pragma once
#ifndef PLATFORM_SYSTEM_IMPL_HPP
#define PLATFORM_SYSTEM_IMPL_HPP
#include "PlatformTypes.hpp"
#include "GlfwInputSource.hpp"
#include <vector>
#include <memory>

/**
 * @file PlatformSystemImpl.hpp
 * @brief Implementation details for the PlatformSystem module, mostly private functions that would otherwise clutter the source code
 * of the platform system
*/


struct GLFWwindow;
class Swapchain;
class PlatformSurface;

namespace input
{
    class FrameAssembler;
}

struct PlatformSystemImpl
{
    PlatformSystemImpl(const PlatformWindowCreateInfo& createInfo);
    ~PlatformSystemImpl();
    struct GLFWwindow* Window = nullptr;
    DisplayInfo ActiveDisplay;
    PlatformWindowMode WindowMode{ PlatformWindowMode::Windowed };
    std::vector<DisplayInfo> AllDisplays;
    std::unique_ptr<PlatformSurface> ActiveSurface;
    std::unique_ptr<Swapchain> ActiveSwapchain;
    GlfwInputSource InputSource;
    // Deletes GLFWwindow, but does not terminate GLFW (done in dtor)
    void Destroy();
    void Update();
    void WaitForEvents();
    void SetInputAssembler(input::FrameAssembler* assembler);
};

#endif //!PLATFORM_SYSTEM_IMPL_HPP
