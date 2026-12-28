#include "OpenSourceFile.hpp"
#include "SourceTable.hpp"
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace cc::detail
{
    std::optional<SourceBytes> OpenSourceFile(const std::filesystem::path& path)
    {
        std::ifstream file{ path, std::ios::binary | std::ios::ate };

        if (!file.is_open())
        {
            return std::nullopt;
        }

        const std::streamoff size = file.tellg();

        if (size <= 0)
        {
            return std::nullopt;
        }

        std::vector<std::byte> bytes(static_cast<size_t>(size));
        file.seekg(0);
        file.read(reinterpret_cast<char*>(bytes.data()), size);

        if (file.gcount() != size)
        {
            return std::nullopt;
        }

        const std::shared_ptr<const std::vector<std::byte>> copy =
            std::make_shared<const std::vector<std::byte>>(std::move(bytes));

        return SourceBytes{ .Bytes = *copy, .Owner = copy };
    }
}
