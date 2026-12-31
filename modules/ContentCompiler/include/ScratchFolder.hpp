#pragma once
#ifndef DIAMOND_DOGS_CC_SCRATCH_FOLDER_HPP
#define DIAMOND_DOGS_CC_SCRATCH_FOLDER_HPP
#include "ContentDiagnostic.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>

namespace cc
{
    // The folder where the outside programs of this process work. Each run gets a folder of its own in it. Windows only.
    class ScratchFolder
    {
    public:
        // Makes a folder for this process inside parent, and deletes the ones that ended processes left there. Several
        // processes can share a parent.
        [[nodiscard]] static std::expected<std::unique_ptr<ScratchFolder>, Diagnostic> Open(
            const std::filesystem::path& parent);

        // Deletes the folder of this process.
        ~ScratchFolder();
        // The executor holds a non-owning pointer.
        ScratchFolder(const ScratchFolder&) = delete;
        ScratchFolder& operator=(const ScratchFolder&) = delete;
        ScratchFolder(ScratchFolder&&) = delete;
        ScratchFolder& operator=(ScratchFolder&&) = delete;

        // Returns a path that no other run gets. The caller creates and deletes the folder.
        [[nodiscard]] std::filesystem::path NextRunFolder();

    private:
        explicit ScratchFolder(std::filesystem::path _folder);

        std::filesystem::path folder;
        int64_t runCount{ 0 };
    };
}

#endif // !DIAMOND_DOGS_CC_SCRATCH_FOLDER_HPP
