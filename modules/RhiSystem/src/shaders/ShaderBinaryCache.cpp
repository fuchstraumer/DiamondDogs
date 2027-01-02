#include "ShaderBinaryCache.hpp"
#include "Device.hpp"
#include "RhiHandle.hpp"
#include "content/HashSink.hpp"
#include "content/Key.hpp"
#include "process/ProcessIdentity.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <type_traits>

namespace rhi
{
    namespace
    {
        // "DDSB" little-endian. Raise k_FormatVersion when the layout of the file changes
        constexpr uint32_t k_Magic = 0x42534444u;
        constexpr uint32_t k_FormatVersion = 1u;

        // The file: this header, then per stage a uint64 size and the blob. DataSize and the checksum cover all
        // that follows the header
        struct EntryHeader
        {
            uint32_t Magic{ 0u };
            uint32_t FormatVersion{ 0u };
            std::array<uint8_t, 16> BinaryUuid{};
            uint32_t BinaryVersion{ 0u };
            uint32_t DriverVersion{ 0u };
            uint32_t VendorId{ 0u };
            uint32_t DeviceId{ 0u };
            uint64_t KeyLow{ 0u };
            uint64_t KeyHigh{ 0u };
            uint64_t StageCount{ 0u };
            uint64_t DataSize{ 0u };
            uint64_t ChecksumLow{ 0u };
            uint64_t ChecksumHigh{ 0u };
        };

        static_assert(std::is_trivially_copyable_v<EntryHeader>);

        [[nodiscard]] foundation::content::Hash128 Checksum(std::span<const std::byte> data) noexcept
        {
            foundation::content::HashSink sink;
            sink.WriteRawBytes(data);
            return sink.Finish();
        }
    }

    ShaderBinaryCache::ShaderBinaryCache(const Device& device, const std::filesystem::path& folder) :
        folder{ folder }
    {
        VkPhysicalDeviceShaderObjectPropertiesEXT shaderObject{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &shaderObject };
        vkGetPhysicalDeviceProperties2(device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties);

        std::ranges::copy(shaderObject.shaderBinaryUUID, binaryUuid.begin());
        binaryVersion = shaderObject.shaderBinaryVersion;
        driverVersion = properties.properties.driverVersion;
        vendorId = properties.properties.vendorID;
        deviceId = properties.properties.deviceID;

        std::error_code error;
        std::filesystem::create_directories(this->folder, error);
    }

    ShaderBinaryCache::~ShaderBinaryCache()
    {
    }

    bool ShaderBinaryCache::Load(const ShaderBinaryKey& key, size_t stage_count,
                                 std::vector<std::vector<std::byte>>& out_stages)
    {
        out_stages.clear();
        const std::filesystem::path path = EntryPath(key);
        std::error_code sizeError;
        const uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
        std::ifstream file(path, std::ios::binary);

        // no entry: a plain miss, not a rejected entry
        if (sizeError || !file)
        {
            return false;
        }

        EntryHeader header{};
        file.read(reinterpret_cast<char*>(&header), sizeof(header));

        const bool headerMatches = file.gcount() == static_cast<std::streamsize>(sizeof(header)) &&
                                   header.Magic == k_Magic &&
                                   header.FormatVersion == k_FormatVersion &&
                                   header.BinaryUuid == binaryUuid &&
                                   header.BinaryVersion == binaryVersion &&
                                   header.DriverVersion == driverVersion &&
                                   header.VendorId == vendorId &&
                                   header.DeviceId == deviceId &&
                                   header.KeyLow == key.Low &&
                                   header.KeyHigh == key.High &&
                                   header.StageCount == stage_count &&
                                   fileSize - sizeof(header) == header.DataSize;

        if (!headerMatches)
        {
            ++counts.Rejected;
            return false;
        }

        // the header check above proved that the file holds exactly DataSize more bytes
        std::vector<std::byte> data;
        data.resize(header.DataSize);
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));

        const foundation::content::Hash128 checksum = Checksum(std::span{ data.data(), header.DataSize });
        const bool dataMatches = file.gcount() == static_cast<std::streamsize>(header.DataSize) &&
                                 checksum.Low == header.ChecksumLow &&
                                 checksum.High == header.ChecksumHigh;

        if (!dataMatches)
        {
            ++counts.Rejected;
            return false;
        }

        size_t offset = 0u;
        out_stages.resize(stage_count);

        for (std::vector<std::byte>& stage : out_stages)
        {
            uint64_t size = 0u;
            const bool sizeFits = header.DataSize - offset >= sizeof(size);

            if (sizeFits)
            {
                std::memcpy(&size, data.data() + offset, sizeof(size));
                offset += sizeof(size);
            }

            if (!sizeFits || size == 0u || header.DataSize - offset < size)
            {
                out_stages.clear();
                ++counts.Rejected;
                return false;
            }

            stage.assign(data.begin() + offset, data.begin() + offset + size);
            offset += size;
        }

        if (offset != header.DataSize)
        {
            out_stages.clear();
            ++counts.Rejected;
            return false;
        }

        return true;
    }

    void ShaderBinaryCache::Store(const ShaderBinaryKey& key, std::span<const std::vector<std::byte>> stages)
    {
        std::vector<std::byte> data;

        for (const std::vector<std::byte>& stage : stages)
        {
            const uint64_t size = stage.size();
            const auto sizeBytes = std::as_bytes(std::span{ &size, 1u });
            data.insert(data.end(), sizeBytes.begin(), sizeBytes.end());
            data.insert(data.end(), stage.begin(), stage.end());
        }

        const foundation::content::Hash128 checksum = Checksum(data);

        EntryHeader header{};
        header.Magic = k_Magic;
        header.FormatVersion = k_FormatVersion;
        header.BinaryUuid = binaryUuid;
        header.BinaryVersion = binaryVersion;
        header.DriverVersion = driverVersion;
        header.VendorId = vendorId;
        header.DeviceId = deviceId;
        header.KeyLow = key.Low;
        header.KeyHigh = key.High;
        header.StageCount = stages.size();
        header.DataSize = data.size();
        header.ChecksumLow = checksum.Low;
        header.ChecksumHigh = checksum.High;

        // the temporary name is unique to this process and this object, so two writers never share one
        const std::filesystem::path target = EntryPath(key);
        std::filesystem::path temporary = target;
        temporary += std::format(".{}.{:x}.tmp", foundation::process::CurrentProcess().Id, reinterpret_cast<uintptr_t>(this));

        bool written = false;

        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(&header), sizeof(header));
            file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            file.close();
            written = !file.fail();
        }

        // std::filesystem::rename replaces the target in one step (MoveFileExW with MOVEFILE_REPLACE_EXISTING)
        std::error_code error;

        if (written)
        {
            std::filesystem::rename(temporary, target, error);
        }

        if (!written || error)
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            ++counts.WriteFailures;
            return;
        }

        ++counts.Writes;
    }

    void ShaderBinaryCache::CountHit() noexcept
    {
        ++counts.Hits;
    }

    void ShaderBinaryCache::CountMiss() noexcept
    {
        ++counts.Misses;
    }

    ShaderBinaryCacheCounts ShaderBinaryCache::Counts() const noexcept
    {
        return counts;
    }

    const std::filesystem::path& ShaderBinaryCache::Folder() const noexcept
    {
        return folder;
    }

    std::filesystem::path ShaderBinaryCache::EntryPath(const ShaderBinaryKey& key) const
    {
        std::array<char, 32> hex{};
        foundation::content::WriteHexWords(key.High, key.Low, hex);
        return folder / std::string{ hex.data(), hex.size() };
    }

    std::span<const uint8_t, 16> ShaderBinaryCache::BinaryUuid() const noexcept
    {
        return binaryUuid;
    }

}
