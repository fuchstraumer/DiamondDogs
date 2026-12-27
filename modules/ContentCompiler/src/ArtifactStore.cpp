#include "ArtifactStore.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "OpenSourceFile.hpp"
#include "SourceTable.hpp"
#include "WriteWholeFile.hpp"
#include "content/HashSink.hpp"
#include "content/Key.hpp"
#include "content/RecipeKey.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
    using foundation::content::RecipeKey;

    constexpr std::array<char, 8> k_Magic{ 'D', 'D', 'C', 'C', 'R', 'E', 'S', '\0' };
    constexpr uint32_t k_FormatVersion = 1;
    constexpr uint64_t k_PayloadAlignment = 64;
    constexpr size_t k_KeyTextSize = 32;
    constexpr size_t k_MaxNameSize = 64;
    constexpr std::string_view k_EntryExtension = ".ccresult";
    constexpr std::string_view k_UnfinishedExtension = ".part";
    // the prefix also keeps a name such as "con" from being a device on Windows
    constexpr std::string_view k_NamePrefix = "name-";
    constexpr std::string_view k_NameExtension = ".txt";

    // The file: this, one StoredOutput for each output, the recipe, the origin, then each output on a multiple of 64.
    // Everything before the first output is the head.
    struct StoredHeader
    {
        std::array<char, 8> Magic{};
        uint32_t FormatVersion{ 0 };
        uint32_t OutputCount{ 0 };
        uint64_t KeyLow{ 0 };
        uint64_t KeyHigh{ 0 };
        uint64_t RecipeSize{ 0 };
        uint64_t OriginSize{ 0 };
        uint64_t FileSize{ 0 };
        // of the head, with these two fields at zero
        uint64_t HeadHashLow{ 0 };
        uint64_t HeadHashHigh{ 0 };
    };

    struct StoredOutput
    {
        uint64_t Offset{ 0 };
        uint64_t Size{ 0 };
        uint64_t HashLow{ 0 };
        uint64_t HashHigh{ 0 };
    };

    static_assert(std::has_unique_object_representations_v<StoredHeader> && sizeof(StoredHeader) == 72);
    static_assert(std::has_unique_object_representations_v<StoredOutput> && sizeof(StoredOutput) == 32);

    struct StoredHead
    {
        std::vector<StoredOutput> Outputs;
        std::span<const std::byte> Recipe;
    };

    struct StoredFile
    {
        std::filesystem::path Path;
        RecipeKey Key;
        uint64_t Size{ 0 };
        std::filesystem::file_time_type LastUsed;
    };

    [[nodiscard]] uint64_t AlignUp(uint64_t value) noexcept;
    template<typename T>
    void AppendObject(std::vector<std::byte>& bytes, const T& value);
    [[nodiscard]] foundation::content::Hash128 HashHead(StoredHeader header, std::span<const std::byte> rest);
    // Checks the head of a file against its own hash, and each offset and size against the file.
    [[nodiscard]] cc::StoreResult<StoredHead> ReadHead(std::span<const std::byte> file, const RecipeKey& key);
    [[nodiscard]] std::optional<RecipeKey> ParseKey(std::string_view text);
    [[nodiscard]] bool IsValidName(std::string_view name);
    // UTF-8, because path::string throws for a name that the system code page does not have
    [[nodiscard]] std::string TextOf(const std::filesystem::path& path);
    // Moves the finished file to its real name in one step. On failure it removes the unfinished one.
    [[nodiscard]] bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target);
    [[nodiscard]] std::filesystem::path UnfinishedPathOf(const std::filesystem::path& target);
    // Only files with the exact name of a result, so nothing else in the folder is ever deleted.
    [[nodiscard]] std::vector<StoredFile> ListResults(const std::filesystem::path& folder);
}

namespace cc
{

std::string_view ToString(StoreError error) noexcept
{
    switch (error)
    {
    case StoreError::Invalid:
        return "Invalid";
    case StoreError::Success:
        return "Success";
    case StoreError::Missing:
        return "no result with this key is stored, or its file cannot be opened";
    case StoreError::NotAResult:
        return "the file is not a stored result";
    case StoreError::OtherVersion:
        return "the file has another format version";
    case StoreError::Damaged:
        return "the file is damaged";
    case StoreError::KeyCollision:
        return "the file was made from another recipe with the same key";
    case StoreError::CannotWrite:
        return "the file cannot be written: the disk is full, or the folder is not writable";
    case StoreError::CannotDelete:
        return "the file cannot be deleted";
    case StoreError::InvalidName:
        return "a name is 1 to 64 letters, digits, spaces, '-' and '_', and does not start or end with a space";
    case StoreError::NameTaken:
        return "the name belongs to another result";
    }

    return "Unknown";
}

std::expected<std::unique_ptr<ArtifactStore>, Diagnostic> ArtifactStore::Open(StoreOptions options)
{
    std::error_code error;
    std::filesystem::create_directories(options.Folder, error);

    if (!std::filesystem::is_directory(options.Folder, error))
    {
        return std::unexpected(Diagnostic
        {
            .Level = Severity::Error,
            .Code = DiagnosticCode::StoreProblem,
            .Message = std::format("the folder \"{}\" for stored results does not exist and cannot be created",
                                   TextOf(options.Folder)),
        });
    }

    std::unique_ptr<ArtifactStore> store{ new ArtifactStore{ std::move(options) } };
    store->removeUnfinishedFiles();
    store->deleteOverLimit(RecipeKey{});

    return store;
}

StoreResult<std::vector<Artifact>> ArtifactStore::Load(const RecipeKey& key, std::span<const std::byte> recipe,
                                                       int32_t output_count)
{
    const std::filesystem::path path = entryPath(key);
    const std::optional<SourceBytes> file = detail::OpenSourceFile(path);

    if (!file.has_value())
    {
        ++counts.Misses;
        return std::unexpected(StoreError::Missing);
    }

    const StoreResult<StoredHead> head = ReadHead(file->Bytes, key);

    if (!head.has_value())
    {
        ++counts.Rejected;
        return std::unexpected(head.error());
    }

    // the key is a hash, so equal bytes decide, as in RecipeTable
    if (!std::ranges::equal(head->Recipe, recipe))
    {
        ++counts.Rejected;
        return std::unexpected(StoreError::KeyCollision);
    }

    if (std::ssize(head->Outputs) != output_count)
    {
        ++counts.Rejected;
        return std::unexpected(StoreError::Damaged);
    }

    std::vector<Artifact> outputs;
    outputs.reserve(head->Outputs.size());

    for (const StoredOutput& stored : head->Outputs)
    {
        Artifact artifact;
        artifact.Kind = ArtifactKind::CpuBytes;
        artifact.Mapped = file->Bytes.subspan(static_cast<size_t>(stored.Offset), static_cast<size_t>(stored.Size));
        artifact.MappedOwner = file->Owner;
        outputs.push_back(std::move(artifact));
    }

    // the time of the last write is the time of the last use: deleteOverLimit reads it. A failure costs only the order
    std::error_code ignored;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ignored);
    ++counts.Hits;

    return outputs;
}

StoreError ArtifactStore::Write(const StoreEntry& entry) const
{
    const uint64_t headSize = sizeof(StoredHeader) + entry.Outputs.size() * sizeof(StoredOutput) +
                              entry.Recipe.size() + options.Origin.size();
    std::vector<StoredOutput> table;
    std::vector<detail::FilePart> parts{ detail::FilePart{} };
    uint64_t fileSize = headSize;

    for (const Artifact* output : entry.Outputs)
    {
        assert(output->Kind == ArtifactKind::CpuBytes && "the Kind concept refuses a stored kind with a GPU output");

        const std::span<const std::byte> bytes = output->ReadBytes();
        const foundation::content::BlobKey hash = foundation::content::HashBlob(bytes);
        const uint64_t offset = AlignUp(fileSize);
        table.push_back(StoredOutput{ offset, bytes.size(), hash.Low, hash.High });
        parts.push_back(detail::FilePart{ offset, bytes });
        fileSize = offset + bytes.size();
    }

    std::vector<std::byte> rest;
    rest.reserve(headSize - sizeof(StoredHeader));

    for (const StoredOutput& output : table)
    {
        AppendObject(rest, output);
    }

    const std::span<const std::byte> origin = std::as_bytes(std::span{ options.Origin });
    rest.insert(rest.end(), entry.Recipe.begin(), entry.Recipe.end());
    rest.insert(rest.end(), origin.begin(), origin.end());

    StoredHeader header
    {
        .Magic = k_Magic,
        .FormatVersion = k_FormatVersion,
        .OutputCount = static_cast<uint32_t>(table.size()),
        .KeyLow = entry.Key.Low,
        .KeyHigh = entry.Key.High,
        .RecipeSize = entry.Recipe.size(),
        .OriginSize = options.Origin.size(),
        .FileSize = fileSize,
    };
    const foundation::content::Hash128 headHash = HashHead(header, rest);
    header.HeadHashLow = headHash.Low;
    header.HeadHashHigh = headHash.High;

    std::vector<std::byte> head;
    head.reserve(headSize);
    AppendObject(head, header);
    head.insert(head.end(), rest.begin(), rest.end());
    parts.front() = detail::FilePart{ 0, head };

    const std::filesystem::path target = entryPath(entry.Key);
    const std::filesystem::path unfinished = UnfinishedPathOf(target);

    if (!detail::WriteWholeFile(unfinished, fileSize, parts))
    {
        std::error_code ignored;
        std::filesystem::remove(unfinished, ignored);

        return StoreError::CannotWrite;
    }

    if (MoveIntoPlace(unfinished, target))
    {
        return StoreError::Success;
    }

    // Windows does not replace a file that is open. Another program can have stored the same result and show it now
    const std::optional<SourceBytes> existing = detail::OpenSourceFile(target);
    const bool isStored = existing.has_value() && ReadHead(existing->Bytes, entry.Key).has_value();

    return isStored ? StoreError::Success : StoreError::CannotWrite;
}

void ArtifactStore::FinishWrite(const RecipeKey& key, StoreError result)
{
    if (result != StoreError::Success)
    {
        ++counts.WriteFailures;
        reportProblem(std::format("the result {} was not stored: {}", foundation::content::ToHex(key), ToString(result)));

        return;
    }

    ++counts.Writes;
    deleteOverLimit(key);
}

StoreError ArtifactStore::Verify(const RecipeKey& key) const
{
    const std::optional<SourceBytes> file = detail::OpenSourceFile(entryPath(key));

    if (!file.has_value())
    {
        return StoreError::Missing;
    }

    const StoreResult<StoredHead> head = ReadHead(file->Bytes, key);

    if (!head.has_value())
    {
        return head.error();
    }

    for (const StoredOutput& output : head->Outputs)
    {
        const std::span<const std::byte> bytes =
            file->Bytes.subspan(static_cast<size_t>(output.Offset), static_cast<size_t>(output.Size));
        const foundation::content::BlobKey hash = foundation::content::HashBlob(bytes);

        if (hash.Low != output.HashLow || hash.High != output.HashHigh)
        {
            return StoreError::Damaged;
        }
    }

    return StoreError::Success;
}

StoreError ArtifactStore::AddName(std::string_view name, const RecipeKey& key)
{
    if (!IsValidName(name))
    {
        return StoreError::InvalidName;
    }

    std::error_code error;

    if (!std::filesystem::is_regular_file(entryPath(key), error))
    {
        return StoreError::Missing;
    }

    const std::filesystem::path path = namePath(name);

    // never silently: the result that has the name now would lose its protection
    if (std::filesystem::exists(path, error))
    {
        const StoreResult<std::vector<StoredName>> names = Names();

        if (!names.has_value())
        {
            return names.error();
        }

        // through the file system, because it decides whether "Pangaea" and "pangaea" are one name
        const auto isThisName = [&](const StoredName& stored)
        {
            std::error_code ignored;
            return std::filesystem::equivalent(namePath(stored.Name), path, ignored);
        };
        const auto found = std::ranges::find_if(*names, isThisName);
        const bool isSameResult = found != names->end() && found->Key == key;

        return isSameResult ? StoreError::Success : StoreError::NameTaken;
    }

    const std::filesystem::path unfinished = UnfinishedPathOf(path);
    std::ofstream file{ unfinished, std::ios::binary | std::ios::trunc };
    file << foundation::content::ToHex(key) << '\n';
    file.close();

    if (file.fail())
    {
        std::filesystem::remove(unfinished, error);
        return StoreError::CannotWrite;
    }

    return MoveIntoPlace(unfinished, path) ? StoreError::Success : StoreError::CannotWrite;
}

StoreError ArtifactStore::RemoveName(std::string_view name)
{
    if (!IsValidName(name))
    {
        return StoreError::InvalidName;
    }

    std::error_code error;
    const bool removed = std::filesystem::remove(namePath(name), error);

    if (error)
    {
        return StoreError::CannotDelete;
    }

    return removed ? StoreError::Success : StoreError::Missing;
}

StoreResult<std::vector<StoredName>> ArtifactStore::Names() const
{
    std::vector<StoredName> names;
    std::error_code error;
    std::filesystem::directory_iterator files{ options.Folder, error };

    for (; !error && files != std::filesystem::directory_iterator{}; files.increment(error))
    {
        const std::string fileName = TextOf(files->path().filename());

        if (!fileName.starts_with(k_NamePrefix) || !fileName.ends_with(k_NameExtension))
        {
            continue;
        }

        std::ifstream file{ files->path(), std::ios::binary };
        std::string text;
        std::getline(file, text);
        const std::optional<RecipeKey> key = ParseKey(text);

        if (!key.has_value())
        {
            return std::unexpected(StoreError::Damaged);
        }

        const size_t nameSize = fileName.size() - k_NamePrefix.size() - k_NameExtension.size();
        names.push_back(StoredName{ fileName.substr(k_NamePrefix.size(), nameSize), *key });
    }

    if (error)
    {
        return std::unexpected(StoreError::Damaged);
    }

    std::ranges::sort(names, {}, &StoredName::Name);

    return names;
}

const StoreCounts& ArtifactStore::Counts() const noexcept
{
    return counts;
}

const std::optional<Diagnostic>& ArtifactStore::LastProblem() const noexcept
{
    return lastProblem;
}

ArtifactStore::ArtifactStore(StoreOptions options) : options{ std::move(options) }
{
}

std::filesystem::path ArtifactStore::entryPath(const RecipeKey& key) const
{
    return options.Folder / (foundation::content::ToHex(key) + std::string{ k_EntryExtension });
}

std::filesystem::path ArtifactStore::namePath(std::string_view name) const
{
    return options.Folder / std::format("{}{}{}", k_NamePrefix, name, k_NameExtension);
}

void ArtifactStore::removeUnfinishedFiles() const
{
    std::vector<std::filesystem::path> unfinished;
    std::error_code error;
    std::filesystem::directory_iterator files{ options.Folder, error };

    for (; !error && files != std::filesystem::directory_iterator{}; files.increment(error))
    {
        const std::string fileName = TextOf(files->path().filename());
        const bool isOurs = fileName.contains(k_EntryExtension) || fileName.starts_with(k_NamePrefix);

        if (isOurs && fileName.ends_with(k_UnfinishedExtension))
        {
            unfinished.push_back(files->path());
        }
    }

    for (const std::filesystem::path& path : unfinished)
    {
        // fails for a file that another program still writes, because that one is open
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
}

void ArtifactStore::deleteOverLimit(const RecipeKey& newest)
{
    const StoreResult<std::vector<StoredName>> names = Names();

    // a name that cannot be read could protect any result, so nothing is deleted
    if (!names.has_value())
    {
        reportProblem(std::format("a name file in \"{}\" cannot be read, so no old result is deleted",
                                  TextOf(options.Folder)));
        return;
    }

    std::vector<StoredFile> files = ListResults(options.Folder);
    const auto hasName = [&](const StoredFile& file)
    {
        return std::ranges::contains(*names, file.Key, &StoredName::Key);
    };
    std::erase_if(files, hasName);
    std::ranges::sort(files, {}, &StoredFile::LastUsed);
    uint64_t total = 0;

    for (const StoredFile& file : files)
    {
        total += file.Size;
    }

    for (const StoredFile& file : files)
    {
        if (total <= options.MaxUnnamedBytes)
        {
            return;
        }

        // a result larger than the limit would otherwise be deleted as soon as it is made
        if (file.Key == newest)
        {
            continue;
        }

        std::error_code error;

        // on Windows this fails while somebody shows the result, and then it goes another time
        if (std::filesystem::remove(file.Path, error))
        {
            total -= file.Size;
            ++counts.Deleted;
        }
    }
}

void ArtifactStore::reportProblem(std::string message)
{
    lastProblem = Diagnostic
    {
        .Level = Severity::Warning,
        .Code = DiagnosticCode::StoreProblem,
        .Message = std::move(message),
    };
}

}

namespace
{
    uint64_t AlignUp(uint64_t value) noexcept
    {
        return (value + k_PayloadAlignment - 1) / k_PayloadAlignment * k_PayloadAlignment;
    }

    template<typename T>
    void AppendObject(std::vector<std::byte>& bytes, const T& value)
    {
        const std::span<const std::byte> valueBytes = std::as_bytes(std::span{ &value, 1 });
        bytes.insert(bytes.end(), valueBytes.begin(), valueBytes.end());
    }

    foundation::content::Hash128 HashHead(StoredHeader header, std::span<const std::byte> rest)
    {
        header.HeadHashLow = 0;
        header.HeadHashHigh = 0;
        foundation::content::HashSink sink;
        sink.WriteRawBytes(std::as_bytes(std::span{ &header, 1 }));
        sink.WriteRawBytes(rest);

        return sink.Finish();
    }

    cc::StoreResult<StoredHead> ReadHead(std::span<const std::byte> file, const RecipeKey& key)
    {
        StoredHeader header;

        if (file.size() < sizeof(header))
        {
            return std::unexpected(cc::StoreError::NotAResult);
        }

        std::memcpy(&header, file.data(), sizeof(header));

        if (header.Magic != k_Magic)
        {
            return std::unexpected(cc::StoreError::NotAResult);
        }

        if (header.FormatVersion != k_FormatVersion)
        {
            return std::unexpected(cc::StoreError::OtherVersion);
        }

        const std::span<const std::byte> afterHeader = file.subspan(sizeof(header));
        const uint64_t tableSize = uint64_t{ header.OutputCount } * sizeof(StoredOutput);
        const uint64_t available = afterHeader.size();
        // one comparison at a time, so that no sum of file values can wrap
        const bool headFits = header.FileSize == file.size() && tableSize <= available &&
                              header.RecipeSize <= available - tableSize &&
                              header.OriginSize <= available - tableSize - header.RecipeSize;

        if (!headFits)
        {
            return std::unexpected(cc::StoreError::Damaged);
        }

        const uint64_t restSize = tableSize + header.RecipeSize + header.OriginSize;
        const foundation::content::Hash128 hash = HashHead(header, afterHeader.first(static_cast<size_t>(restSize)));
        const bool isWhole = hash.Low == header.HeadHashLow && hash.High == header.HeadHashHigh &&
                             header.KeyLow == key.Low && header.KeyHigh == key.High;

        if (!isWhole)
        {
            return std::unexpected(cc::StoreError::Damaged);
        }

        // the hash proves that Write made the table, so its offsets are inside FileSize
        StoredHead head;
        head.Outputs.resize(header.OutputCount);
        head.Recipe = afterHeader.subspan(static_cast<size_t>(tableSize), static_cast<size_t>(header.RecipeSize));

        // an empty table has a null data()
        if (tableSize > 0)
        {
            std::memcpy(head.Outputs.data(), afterHeader.data(), static_cast<size_t>(tableSize));
        }

        return head;
    }

    std::optional<RecipeKey> ParseKey(std::string_view text)
    {
        if (text.size() != k_KeyTextSize)
        {
            return std::nullopt;
        }

        constexpr int32_t k_HexBase = 16;
        const char* const middle = text.data() + k_KeyTextSize / 2;
        const char* const end = text.data() + k_KeyTextSize;
        RecipeKey key;
        const std::from_chars_result high = std::from_chars(text.data(), middle, key.High, k_HexBase);
        const std::from_chars_result low = std::from_chars(middle, end, key.Low, k_HexBase);
        const bool isKey = high.ec == std::errc{} && high.ptr == middle && low.ec == std::errc{} && low.ptr == end;

        return isKey ? std::optional<RecipeKey>{ key } : std::nullopt;
    }

    bool IsValidName(std::string_view name)
    {
        const auto isAllowed = [](char character)
        {
            const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
            const bool isDigit = character >= '0' && character <= '9';

            return isLetter || isDigit || character == ' ' || character == '-' || character == '_';
        };

        return !name.empty() && name.size() <= k_MaxNameSize && name.front() != ' ' && name.back() != ' ' &&
               std::ranges::all_of(name, isAllowed);
    }

    std::string TextOf(const std::filesystem::path& path)
    {
        const std::u8string text = path.generic_u8string();

        return std::string{ text.begin(), text.end() };
    }

    bool MoveIntoPlace(const std::filesystem::path& unfinished, const std::filesystem::path& target)
    {
        std::error_code error;
        std::filesystem::rename(unfinished, target, error);

        if (error)
        {
            std::error_code ignored;
            std::filesystem::remove(unfinished, ignored);
        }

        return !error;
    }

    // Two writers never share a name, also in two programs.
    std::filesystem::path UnfinishedPathOf(const std::filesystem::path& target)
    {
        std::random_device random;
        std::filesystem::path path = target;
        path += std::format(".{:08x}{:08x}{}", random(), random(), k_UnfinishedExtension);

        return path;
    }

    std::vector<StoredFile> ListResults(const std::filesystem::path& folder)
    {
        std::vector<StoredFile> results;
        std::error_code error;
        std::filesystem::directory_iterator files{ folder, error };

        for (; !error && files != std::filesystem::directory_iterator{}; files.increment(error))
        {
            const std::string fileName = TextOf(files->path().filename());

            if (!fileName.ends_with(k_EntryExtension))
            {
                continue;
            }

            const std::string_view stem = std::string_view{ fileName }.substr(0, fileName.size() - k_EntryExtension.size());
            const std::optional<RecipeKey> key = ParseKey(stem);
            std::error_code sizeError;
            std::error_code timeError;
            const uint64_t size = files->file_size(sizeError);
            const std::filesystem::file_time_type lastUsed = files->last_write_time(timeError);

            if (key.has_value() && !sizeError && !timeError)
            {
                results.push_back(StoredFile{ files->path(), *key, size, lastUsed });
            }
        }

        return results;
    }
}
