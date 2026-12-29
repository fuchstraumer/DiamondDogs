#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_LAB_BOOT_HPP
#define DIAMOND_DOGS_NOISE_LAB_LAB_BOOT_HPP
#include "ContentStage.hpp"
#include "CoreStage.hpp"
#include "DeviceStage.hpp"
#include "GpuStage.hpp"
#include "LaunchStage.hpp"
#include "WindowStage.hpp"
#include <span>

struct PlatformWindowCreateInfo;

namespace bootstrap
{
    struct BundleRequest;
    struct DeviceConfig;
    struct Need;
}

namespace noise_lab
{

/** Boot stages for NoiseLab declared in start order so teardown runs in reverse. */
struct LabBoot
{
    bootstrap::LaunchStage Launch;
    bootstrap::CoreStage Core;
    bootstrap::ContentStage Content;
    bootstrap::WindowStage Window;
    bootstrap::DeviceStage Device;
    bootstrap::GpuStage Gpu;
};

[[nodiscard]] bool StartLabBoot(LabBoot& boot,
                                std::span<char* const> arguments,
                                std::span<const bootstrap::BundleRequest> bundles,
                                std::span<const bootstrap::Need> app_needs,
                                const bootstrap::DeviceConfig& config,
                                const PlatformWindowCreateInfo& window_info);

}

#endif // !DIAMOND_DOGS_NOISE_LAB_LAB_BOOT_HPP
