#pragma once
#ifndef RHI_SYSTEM_SHADER_BINARY_CACHE_HPP
#define RHI_SYSTEM_SHADER_BINARY_CACHE_HPP
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace rhi
{
    class Device;

    // The key of one program: XXH3-128 of everything that its vkCreateShadersEXT call reads
    struct ShaderBinaryKey
    {
        uint64_t Low{ 0u };
        uint64_t High{ 0u };
    };

    struct ShaderBinaryCacheCounts
    {
        uint64_t Hits{ 0u };            // programs made from cached binaries
        uint64_t Misses{ 0u };          // programs made from SPIR-V
        uint64_t Rejected{ 0u };        // entries that existed and failed a check (each one is also a miss)
        uint64_t Writes{ 0u };
        uint64_t WriteFailures{ 0u };
    };

    // Shader object binaries on disk, one file per program. ShaderProgram::CreateFromBinary is the caller.
    // Single-threaded per object (no lock). Two objects may share one folder.
    class ShaderBinaryCache
    {
    public:
        // Creates the folder when it is missing. When that fails, every load misses and every store fails.
        ShaderBinaryCache(const Device& device, const std::filesystem::path& folder);

        ShaderBinaryCache(const ShaderBinaryCache&) = delete;
        ShaderBinaryCache& operator=(const ShaderBinaryCache&) = delete;
        ShaderBinaryCache(ShaderBinaryCache&&) = delete;
        ShaderBinaryCache& operator=(ShaderBinaryCache&&) = delete;

        ~ShaderBinaryCache();

        // Returns true when the entry exists and passes every check; writes stage_count blobs into out_stages.
        [[nodiscard]] bool Load(const ShaderBinaryKey& key, size_t stage_count,
                                std::vector<std::vector<std::byte>>& out_stages);

        // Writes a temporary file, then renames it over the entry. Failures increment WriteFailures.
        void Store(const ShaderBinaryKey& key, std::span<const std::vector<std::byte>> stages);

        void CountHit() noexcept;
        void CountMiss() noexcept;

        [[nodiscard]] ShaderBinaryCacheCounts Counts() const noexcept;
        [[nodiscard]] const std::filesystem::path& Folder() const noexcept;
        [[nodiscard]] std::filesystem::path EntryPath(const ShaderBinaryKey& key) const;
        [[nodiscard]] std::span<const uint8_t, 16> BinaryUuid() const noexcept;

    private:
        std::filesystem::path folder;
        std::array<uint8_t, 16> binaryUuid{};
        uint32_t binaryVersion{ 0u };
        uint32_t driverVersion{ 0u };
        uint32_t vendorId{ 0u };
        uint32_t deviceId{ 0u };
        ShaderBinaryCacheCounts counts{};
    };

}

#endif // !RHI_SYSTEM_SHADER_BINARY_CACHE_HPP
