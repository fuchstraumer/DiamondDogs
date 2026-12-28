#include "ArtifactStore.hpp"
#include "ContentDiagnostic.hpp"
#include "ExecutorTypes.hpp"
#include "MoveIntoPlace.hpp"
#include "OpenSourceFile.hpp"
#include "ResultIndex.hpp"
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
    // Prefix also avoids reserved Windows device names such as "CON" or "NUL".
    constexpr std::string_view k_NamePrefix = "name-";
    constexpr std::string_view k_NameExtension = ".txt";
    // A folder of their own, so that reading the names does not list every result.
    constexpr std::string_view k_NamesFolder = "names";
    // NTFS compresses units of 64 KiB, so a smaller file gains almost nothing.
    constexpr uint64_t k_MinBytesToCompress = 64 * 1024;

    // Layout: [StoredHeader, StoredOutput[], recipe bytes, origin bytes] (the "head"), then 64-byte-aligned payloads.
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
        // Hash of the entire head computed with HeadHashLow/HeadHashHigh zeroed.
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

    struct StoredFile
    {
        RecipeKey Key;
        uint64_t DiskBytes{ 0 };
        std::filesystem::file_time_type LastUsed;
    };

    struct StoredHead
    {
        std::vector<StoredOutput> Outputs;
        std::span<const std::byte> Recipe;
    };

    struct StoredLayout
    {
        uint64_t HeadSize{ 0 };
        // One for each output of the entry.
        std::vector<uint64_t> Offsets;
        uint64_t FileSize{ 0 };
    };

    [[nodiscard]] uint64_t AlignUp(uint64_t value) noexcept;
    [[nodiscard]] StoredLayout LayoutOf(const cc::StoreEntry& entry, size_t origin_size);
    template<typename T>
    void AppendObject(std::vector<std::byte>& bytes, const T& value);
    [[nodiscard]] foundation::content::Hash128 HashHead(StoredHeader header, std::span<const std::byte> rest);
    [[nodiscard]] cc::StoreResult<StoredHead> ReadHead(std::span<const std::byte> file, const RecipeKey& key);
    [[nodiscard]] std::optional<RecipeKey> ParseKey(std::string_view text);
    [[nodiscard]] bool IsValidName(std::string_view name);
    // Use generic_u8string() because path::string() throws on non-ANSI characters under Windows code pages.
    [[nodiscard]] std::string TextOf(const std::filesystem::path& path);
    [[nodiscard]] std::filesystem::path UnfinishedPathOf(const std::filesystem::path& target);
    // Matches strictly 32-hex-char .ccresult filenames so unrelated files in Folder are never evicted.
    [[nodiscard]] std::optional<RecipeKey> KeyOfFile(std::string_view file_name);
    void RemoveFiles(std::span<const std::filesystem::path> paths);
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
    case StoreError::NotEnoughDiskSpace:
        return "the disk would have less free space than the store must leave";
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
    store->readFolder();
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
        std::error_code error;

        // another process can have deleted it
        if (index->Contains(key) && !std::filesystem::exists(path, error))
        {
            index->Remove(key);
        }

        ++counts.Misses;
        return std::unexpected(StoreError::Missing);
    }

    const StoreResult<StoredHead> head = ReadHead(file->Bytes, key);

    if (!head.has_value())
    {
        ++counts.Rejected;
        return std::unexpected(head.error());
    }

    // Verify canonical recipe bytes (not just key hash) to detect collisions, matching RecipeTable.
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

    // A result of another process is not in the index yet.
    if (!index->Touch(key))
    {
        index->Add(key, detail::DiskBytesOf(path));
    }

    // The next Open() takes the order of use from the file times.
    std::error_code ignored;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ignored);
    ++counts.Hits;

    return outputs;
}

StoreError ArtifactStore::MakeRoomFor(const StoreEntry& entry)
{
    std::error_code error;
    const std::filesystem::space_info space = std::filesystem::space(options.Folder, error);

    // no answer is no reason to refuse: Write() fails cleanly on a full disk
    return error ? StoreError::Success : MakeRoomFor(entry, space.available);
}

StoreError ArtifactStore::MakeRoomFor(const StoreEntry& entry, uint64_t available_bytes)
{
    const uint64_t fileSize = LayoutOf(entry, options.Origin.size()).FileSize;
    const uint64_t usable = available_bytes > options.MinFreeDiskBytes ? available_bytes - options.MinFreeDiskBytes : 0;

    if (fileSize <= usable)
    {
        return StoreError::Success;
    }

    // the reserve may already be broken, and the file and the reserve can both be any number
    const uint64_t brokenReserve = options.MinFreeDiskBytes > available_bytes ? options.MinFreeDiskBytes - available_bytes : 0;
    const uint64_t missing = brokenReserve + (fileSize - usable);

    if (!readNames() || missing < brokenReserve || index->UnnamedBytes() < missing)
    {
        return StoreError::NotEnoughDiskSpace;
    }

    return deleteOldest(missing, RecipeKey{}) >= missing ? StoreError::Success : StoreError::NotEnoughDiskSpace;
}

StoreError ArtifactStore::Write(const StoreEntry& entry) const
{
    const StoredLayout layout = LayoutOf(entry, options.Origin.size());
    std::vector<StoredOutput> table;
    std::vector<detail::FilePart> parts{ detail::FilePart{} };

    for (size_t index = 0; index < entry.Outputs.size(); ++index)
    {
        assert(entry.Outputs[index]->Kind == ArtifactKind::CpuBytes &&
               "the Kind concept refuses a stored kind with a GPU output");

        const std::span<const std::byte> bytes = entry.Outputs[index]->ReadBytes();
        const foundation::content::BlobKey hash = foundation::content::HashBlob(bytes);
        const uint64_t offset = layout.Offsets[index];
        table.push_back(StoredOutput{ offset, bytes.size(), hash.Low, hash.High });
        parts.push_back(detail::FilePart{ offset, bytes });
    }

    std::vector<std::byte> rest;
    rest.reserve(layout.HeadSize - sizeof(StoredHeader));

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
        .FileSize = layout.FileSize,
    };
    const foundation::content::Hash128 headHash = HashHead(header, rest);
    header.HeadHashLow = headHash.Low;
    header.HeadHashHigh = headHash.High;

    std::vector<std::byte> head;
    head.reserve(layout.HeadSize);
    AppendObject(head, header);
    head.insert(head.end(), rest.begin(), rest.end());
    parts.front() = detail::FilePart{ 0, head };

    const std::filesystem::path target = entryPath(entry.Key);
    const std::filesystem::path unfinished = UnfinishedPathOf(target);

    if (!detail::WriteWholeFile(unfinished, layout.FileSize, parts))
    {
        std::error_code ignored;
        std::filesystem::remove(unfinished, ignored);

        return StoreError::CannotWrite;
    }

    if (options.CompressFiles && layout.FileSize >= k_MinBytesToCompress)
    {
        detail::CompressIfPossible(unfinished);
    }

    if (detail::MoveIntoPlace(unfinished, target))
    {
        return StoreError::Success;
    }

    // On Windows rename fails if another process has target mapped; succeed if a valid result is already present.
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
    index->Add(key, detail::DiskBytesOf(entryPath(key)));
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

    std::filesystem::create_directories(namesFolder(), error);
    const std::filesystem::path path = namePath(name);

    // Refuse overwriting an existing pin so the previously named result cannot silently lose protection.
    if (std::filesystem::exists(path, error))
    {
        const StoreResult<std::vector<StoredName>> names = Names();

        if (!names.has_value())
        {
            return names.error();
        }

        // Delegate case-sensitivity comparison to the filesystem via equivalent().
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

    if (!detail::MoveIntoPlace(unfinished, path))
    {
        return StoreError::CannotWrite;
    }

    // If this fails, nothing is deleted until the names can be read again.
    [[maybe_unused]] const bool isRead = readNames();

    return StoreError::Success;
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

    [[maybe_unused]] const bool isRead = readNames();

    return removed ? StoreError::Success : StoreError::Missing;
}

StoreResult<std::vector<StoredName>> ArtifactStore::Names() const
{
    std::vector<StoredName> names;
    std::error_code error;

    // AddName() makes the folder
    if (!std::filesystem::exists(namesFolder(), error) && !error)
    {
        return names;
    }

    std::filesystem::directory_iterator files{ namesFolder(), error };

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

ArtifactStore::ArtifactStore(StoreOptions options)
    : options{ std::move(options) }, index{ std::make_unique<ResultIndex>() }
{
}

ArtifactStore::~ArtifactStore() = default;

std::filesystem::path ArtifactStore::entryPath(const RecipeKey& key) const
{
    return options.Folder / (foundation::content::ToHex(key) + std::string{ k_EntryExtension });
}

std::filesystem::path ArtifactStore::namePath(std::string_view name) const
{
    return namesFolder() / std::format("{}{}{}", k_NamePrefix, name, k_NameExtension);
}

std::filesystem::path ArtifactStore::namesFolder() const
{
    return options.Folder / k_NamesFolder;
}

void ArtifactStore::readFolder()
{
    ++counts.FolderScans;
    std::vector<StoredFile> results;
    std::vector<std::filesystem::path> unfinished;

    for (const std::filesystem::path& folder : { options.Folder, namesFolder() })
    {
        std::error_code error;
        std::filesystem::directory_iterator files{ folder, error };

        for (; !error && files != std::filesystem::directory_iterator{}; files.increment(error))
        {
            const std::string fileName = TextOf(files->path().filename());
            const bool isOurs = fileName.contains(k_EntryExtension) || fileName.starts_with(k_NamePrefix);

            if (isOurs && fileName.ends_with(k_UnfinishedExtension))
            {
                unfinished.push_back(files->path());
                continue;
            }

            const std::optional<RecipeKey> key = KeyOfFile(fileName);
            std::error_code timeError;
            const std::filesystem::file_time_type lastUsed = files->last_write_time(timeError);

            if (key.has_value() && !timeError)
            {
                results.push_back(StoredFile{ *key, detail::DiskBytesOf(files->path()), lastUsed });
            }
        }
    }

    RemoveFiles(unfinished);
    std::ranges::sort(results, {}, &StoredFile::LastUsed);

    for (const StoredFile& result : results)
    {
        index->Add(result.Key, result.DiskBytes);
    }
}

void ArtifactStore::deleteOverLimit(const RecipeKey& newest)
{
    if (index->UnnamedBytes() <= options.MaxUnnamedBytes || !readNames())
    {
        return;
    }

    if (index->UnnamedBytes() > options.MaxUnnamedBytes)
    {
        // The entry that was just written stays, even if it alone exceeds MaxUnnamedBytes.
        deleteOldest(index->UnnamedBytes() - options.MaxUnnamedBytes, newest);
    }
}

bool ArtifactStore::readNames()
{
    const StoreResult<std::vector<StoredName>> names = Names();

    // Abort eviction if any pin file is unreadable so a protected result cannot be deleted.
    if (!names.has_value())
    {
        reportProblem(std::format("a name file in \"{}\" cannot be read, so no old result is deleted",
                                  TextOf(namesFolder())));
        return false;
    }

    std::vector<RecipeKey> keys;
    keys.reserve(names->size());

    for (const StoredName& name : *names)
    {
        keys.push_back(name.Key);
    }

    index->SetNamed(keys);

    return true;
}

uint64_t ArtifactStore::deleteOldest(uint64_t bytes_to_free, const RecipeKey& kept)
{
    uint64_t freed = 0;
    auto next = index->Results().begin();

    while (next != index->Results().end() && freed < bytes_to_free)
    {
        // Remove() ends the life of the element, so the iterator moves on first.
        const IndexedResult result = *next;
        ++next;

        if (result.Key == kept || index->IsNamed(result.Key))
        {
            continue;
        }

        std::error_code error;
        const bool removed = std::filesystem::remove(entryPath(result.Key), error);

        // On Windows remove() fails while mapped in a viewer; it stays in the index for a later write.
        if (error)
        {
            continue;
        }

        // Without an error, another process deleted it before, and its space is free too.
        counts.Deleted += removed ? 1 : 0;
        freed += result.Bytes;
        index->Remove(result.Key);
    }

    return freed;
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

    StoredLayout LayoutOf(const cc::StoreEntry& entry, size_t origin_size)
    {
        StoredLayout layout;
        layout.HeadSize = sizeof(StoredHeader) + entry.Outputs.size() * sizeof(StoredOutput) + entry.Recipe.size() +
                          origin_size;
        layout.Offsets.reserve(entry.Outputs.size());
        layout.FileSize = layout.HeadSize;

        for (const cc::Artifact* output : entry.Outputs)
        {
            const uint64_t offset = AlignUp(layout.FileSize);
            layout.Offsets.push_back(offset);
            layout.FileSize = offset + output->ReadBytes().size();
        }

        return layout;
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
        // Subtract incrementally to prevent uint64 overflow on untrusted file sizes.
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

        // Head hash validates that Write() generated the offset table within FileSize.
        StoredHead head;
        head.Outputs.resize(header.OutputCount);
        head.Recipe = afterHeader.subspan(static_cast<size_t>(tableSize), static_cast<size_t>(header.RecipeSize));

        // Guard memcpy against null data() when OutputCount == 0.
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

    // Random suffix prevents temp-file collisions across concurrent writers and processes.
    std::filesystem::path UnfinishedPathOf(const std::filesystem::path& target)
    {
        std::random_device random;
        std::filesystem::path path = target;
        path += std::format(".{:08x}{:08x}{}", random(), random(), k_UnfinishedExtension);

        return path;
    }

    std::optional<RecipeKey> KeyOfFile(std::string_view file_name)
    {
        if (!file_name.ends_with(k_EntryExtension))
        {
            return std::nullopt;
        }

        return ParseKey(file_name.substr(0, file_name.size() - k_EntryExtension.size()));
    }

    void RemoveFiles(std::span<const std::filesystem::path> paths)
    {
        for (const std::filesystem::path& path : paths)
        {
            // Fails harmlessly if another process currently holds the file open.
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    }
}
