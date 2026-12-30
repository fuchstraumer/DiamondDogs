#pragma once
#ifndef DIAMOND_DOGS_NOISE_LAB_SCREEN_CAPTURE_HPP
#define DIAMOND_DOGS_NOISE_LAB_SCREEN_CAPTURE_HPP
#include "FrameCapture.hpp"
#include <string>

class ResourceContext;
class Swapchain;

namespace loom
{
    class RecordContext;
}

namespace noise_lab
{

/** Captures a single rendered swapchain frame to captures/<file_stem>.png when armed. */
class ScreenCapture
{
public:
    ScreenCapture(ResourceContext& resources, const Swapchain& swapchain, std::string file_stem);

    [[nodiscard]] bool IsWanted() const noexcept;
    void Arm() noexcept;
    void Record(loom::RecordContext& context);
    // Flushes pending capture writes; returns false if a requested capture was not written.
    [[nodiscard]] bool Finish();

private:
    const Swapchain* target{ nullptr };
    std::string stem;
    capture::FrameCapture writer;
    bool isArmed{ false };
    bool isRecorded{ false };
};

}

#endif // !DIAMOND_DOGS_NOISE_LAB_SCREEN_CAPTURE_HPP
