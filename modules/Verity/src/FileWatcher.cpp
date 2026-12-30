#include "verity/FileWatcher.hpp"
#include "io/TextFile.hpp"
#include "nlohmann/json_fwd.hpp"
#include "verity/FileWriter.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vy
{
namespace
{
#if defined(_WIN32)
    HANDLE ToWinHandle(void* ptr) noexcept
    {
        return static_cast<HANDLE>(ptr);
    }
#endif

    std::optional<AssetId> TryParseAssetIdFromText(std::string_view file_text)
    {
        const nlohmann::json parsed = nlohmann::json::parse(file_text.begin(), file_text.end(), nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object())
        {
            return std::nullopt;
        }

        const auto idIt = parsed.find("id");
        if (idIt == parsed.end() || !idIt->is_string())
        {
            return std::nullopt;
        }

        return ParseAssetId(idIt->get<std::string>());
    }

    std::optional<std::string> ReadFileWithRetry(const std::filesystem::path& full_path)
    {
        constexpr int32_t k_MaxAttempts = 3;
        for (int32_t attempt = 0; attempt < k_MaxAttempts; ++attempt)
        {
            std::optional<std::string> text = foundation::io::ReadTextFile(full_path);
            if (text.has_value())
            {
                return text;
            }

            if (attempt + 1 < k_MaxAttempts)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }

        return std::nullopt;
    }

    std::string NormalizeRelativePath(const std::filesystem::path& assets_root,
                                      const std::filesystem::path& full_path)
    {
        std::error_code ec;
        const std::filesystem::path rel = std::filesystem::relative(full_path, assets_root, ec);
        if (ec)
        {
            return full_path.generic_string();
        }

        return rel.generic_string();
    }
} // namespace

FileWatcher::FileWatcher(std::filesystem::path assets_root,
                         OutsideEditFn callback_fn,
                         void* user_data) :
    assetsRoot{ std::move(assets_root) },
    callback{ callback_fn },
    userData{ user_data }
{
#if defined(_WIN32)
    stopEvent = static_cast<void*>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    scanEvent = static_cast<void*>(CreateEventW(nullptr, FALSE, FALSE, nullptr));
#endif
}

FileWatcher::~FileWatcher()
{
    Stop();

#if defined(_WIN32)
    if (stopEvent != nullptr)
    {
        CloseHandle(ToWinHandle(stopEvent));
        stopEvent = nullptr;
    }

    if (scanEvent != nullptr)
    {
        CloseHandle(ToWinHandle(scanEvent));
        scanEvent = nullptr;
    }
#endif
}

void FileWatcher::SeedKnownFile(const AssetId& id,
                                std::string_view relative_disk_path,
                                const BlobDigest& hash,
                                Revision rev)
{
    knownById.insert_or_assign(id, KnownFileInfo
    {
        .RelativeDiskPath = std::string{ relative_disk_path },
        .LastHash = hash,
        .LastRevision = rev,
    });
}

void FileWatcher::NotifyHostWrite(const FileWrittenAck& ack) noexcept
{
    static_cast<void>(ackRing.TryPush(ack));
}

void FileWatcher::Start()
{
    bool expected = false;
    if (!running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }

    stopRequested.store(false, std::memory_order_release);

#if defined(_WIN32)
    if (stopEvent != nullptr)
    {
        ResetEvent(ToWinHandle(stopEvent));
    }
#endif

    watcherThread = std::thread([this]() { runLoop(); });
}

void FileWatcher::Stop()
{
    if (!running.load(std::memory_order_acquire))
    {
        return;
    }

    stopRequested.store(true, std::memory_order_release);

#if defined(_WIN32)
    if (stopEvent != nullptr)
    {
        SetEvent(ToWinHandle(stopEvent));
    }
#endif

    if (watcherThread.joinable())
    {
        watcherThread.join();
    }

    running.store(false, std::memory_order_release);
}

void FileWatcher::ScanNow()
{
    if (running.load(std::memory_order_acquire))
    {
#if defined(_WIN32)
        const uint64_t target = requestedScanSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (scanEvent != nullptr)
        {
            SetEvent(ToWinHandle(scanEvent));
        }

        uint64_t current = completedScanSeq.load(std::memory_order_acquire);
        while (current < target)
        {
            if (!running.load(std::memory_order_acquire))
            {
                break;
            }

            completedScanSeq.wait(current, std::memory_order_acquire);
            current = completedScanSeq.load(std::memory_order_acquire);
        }
#endif
        return;
    }

    scanAllFiles();
}

void FileWatcher::drainAcks() noexcept
{
    while (const std::optional<FileWrittenAck> ack = ackRing.TryPop())
    {
        if (ack->WasDelete != 0)
        {
            const auto it = knownById.find(ack->Id);
            if (it != knownById.end())
            {
                it->second.Deleted = true;
                it->second.LastRevision = Revision{ ack->WrittenRevision };
            }
            else
            {
                knownById.insert_or_assign(ack->Id, KnownFileInfo
                {
                    .RelativeDiskPath = {},
                    .LastHash = {},
                    .LastRevision = Revision{ ack->WrittenRevision },
                    .Deleted = true,
                });
            }
            continue;
        }

        const auto it = knownById.find(ack->Id);
        if (it != knownById.end())
        {
            it->second.Deleted = false;
            it->second.LastHash = ack->WrittenHash;
            it->second.LastRevision = Revision{ ack->WrittenRevision };
        }
        else
        {
            knownById.insert_or_assign(ack->Id, KnownFileInfo
            {
                .RelativeDiskPath = {},
                .LastHash = ack->WrittenHash,
                .LastRevision = Revision{ ack->WrittenRevision },
                .Deleted = false,
            });
        }
    }
}

void FileWatcher::inspectFile(const std::filesystem::path& full_path, std::string_view relative_path)
{
    if (!relative_path.ends_with(".vy.json"))
    {
        return;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(full_path, ec))
    {
        return;
    }

    const std::optional<std::string> text = ReadFileWithRetry(full_path);
    if (!text.has_value())
    {
        return;
    }

    const BlobDigest fileHash = HashCanonicalJson(*text);
    std::optional<AssetId> knownId = TryParseAssetIdFromText(*text);

    auto knownIt = knownId.has_value() ? knownById.find(*knownId) : knownById.end();
    if (knownIt == knownById.end())
    {
        for (auto it = knownById.begin(); it != knownById.end(); ++it)
        {
            if (it->second.RelativeDiskPath == relative_path)
            {
                knownIt = it;
                knownId = it->first;
                break;
            }
        }
    }

    if (knownIt != knownById.end())
    {
        if (knownIt->second.LastHash == fileHash)
        {
            return;
        }

        if (knownIt->second.Deleted)
        {
            knownIt->second.Deleted = false;
            knownIt->second.LastHash = fileHash;
            knownIt->second.RelativeDiskPath = std::string{ relative_path };

            if (callback != nullptr)
            {
                callback(userData, relative_path, *text, fileHash, std::nullopt, Revision{ 0 });
            }
            return;
        }

        const Revision lastRev = knownIt->second.LastRevision;
        knownIt->second.LastHash = fileHash;
        knownIt->second.RelativeDiskPath = std::string{ relative_path };

        if (callback != nullptr)
        {
            callback(userData, relative_path, *text, fileHash, knownId, lastRev);
        }
        return;
    }

    if (callback != nullptr)
    {
        callback(userData, relative_path, *text, fileHash, knownId, Revision{ 0 });
    }
}

void FileWatcher::scanAllFiles()
{
    drainAcks();

    std::error_code ec;
    if (!std::filesystem::exists(assetsRoot, ec) || !std::filesystem::is_directory(assetsRoot, ec))
    {
        return;
    }

    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(assetsRoot, ec))
    {
        if (ec)
        {
            break;
        }

        if (!entry.is_regular_file(ec))
        {
            continue;
        }

        const std::string relPath = NormalizeRelativePath(assetsRoot, entry.path());
        inspectFile(entry.path(), relPath);
    }
}

void FileWatcher::runLoop()
{
#if defined(_WIN32)
    HANDLE dirHandle = CreateFileW(assetsRoot.c_str(),
                                   FILE_LIST_DIRECTORY,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr,
                                   OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                                   nullptr);

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (dirHandle == INVALID_HANDLE_VALUE || ioEvent == nullptr)
    {
        if (dirHandle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(dirHandle);
        }
        if (ioEvent != nullptr)
        {
            CloseHandle(ioEvent);
        }
        return;
    }

    alignas(DWORD) std::array<uint8_t, 16384> buffer{};
    OVERLAPPED overlapped{};
    overlapped.hEvent = ioEvent;

    const auto issueRead = [&]() -> bool
    {
        ResetEvent(ioEvent);
        overlapped = OVERLAPPED{};
        overlapped.hEvent = ioEvent;
        const BOOL ok = ReadDirectoryChangesW(dirHandle,
                                              buffer.data(),
                                              static_cast<DWORD>(buffer.size()),
                                              TRUE,
                                              FILE_NOTIFY_CHANGE_FILE_NAME |
                                                  FILE_NOTIFY_CHANGE_LAST_WRITE |
                                                  FILE_NOTIFY_CHANGE_SIZE,
                                              nullptr,
                                              &overlapped,
                                              nullptr);
        return ok != 0;
    };

    bool readPending = issueRead();
    HANDLE handles[3]{ ioEvent, ToWinHandle(stopEvent), ToWinHandle(scanEvent) };

    while (!stopRequested.load(std::memory_order_acquire))
    {
        const DWORD waitResult = WaitForMultipleObjects(3, handles, FALSE, INFINITE);

        if (waitResult == WAIT_OBJECT_0 + 1)
        {
            break;
        }

        if (waitResult == WAIT_OBJECT_0 + 2)
        {
            const uint64_t scanTarget = requestedScanSeq.load(std::memory_order_acquire);
            scanAllFiles();
            completedScanSeq.store(scanTarget, std::memory_order_release);
            completedScanSeq.notify_all();
            continue;
        }

        if (waitResult == WAIT_OBJECT_0 && readPending)
        {
            DWORD bytesTransferred = 0;
            if (GetOverlappedResult(dirHandle, &overlapped, &bytesTransferred, FALSE) && bytesTransferred > 0)
            {
                drainAcks();

                DWORD offset = 0;
                for (;;)
                {
                    const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
                    if (info->Action != FILE_ACTION_REMOVED && info->Action != FILE_ACTION_RENAMED_OLD_NAME)
                    {
                        const std::wstring wideRel{ info->FileName, info->FileNameLength / sizeof(WCHAR) };
                        const std::filesystem::path fullPath = assetsRoot / wideRel;
                        const std::string relPath = std::filesystem::path{ wideRel }.generic_string();
                        inspectFile(fullPath, relPath);
                    }

                    if (info->NextEntryOffset == 0)
                    {
                        break;
                    }
                    offset += info->NextEntryOffset;
                }
            }

            readPending = issueRead();
        }
    }

    if (readPending)
    {
        CancelIoEx(dirHandle, &overlapped);
        DWORD ignored = 0;
        GetOverlappedResult(dirHandle, &overlapped, &ignored, TRUE);
    }

    CloseHandle(ioEvent);
    CloseHandle(dirHandle);
#else
    while (!stopRequested.load(std::memory_order_acquire))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
}
} // namespace vy
