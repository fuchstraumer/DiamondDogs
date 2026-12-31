#pragma once
#ifndef DIAMOND_DOGS_VERITY_VERITY_RESULT_HPP
#define DIAMOND_DOGS_VERITY_VERITY_RESULT_HPP
#include "verity/VerityRefs.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vy
{
enum class DiagnosticSeverity : uint8_t
{
    Invalid = 0,
    Warning,
    Error,
};

enum class VerityCode : uint16_t
{
    Invalid = 0,
    Success = 1,
    RegistryFrozen,
    DuplicateTypeName,
    EmptyTypeName,
    EmptyShortType,
    InvalidStorageKind,
    InvalidSchemaVersion,
    InvalidMigrationChain,
    SchemaMismatch,
    BlobInvalidDigest,
    BlobNotFound,
    BlobSizeMismatch,
    BlobDigestMismatch,
    BlobIoError,
    ParseError,
    UnsupportedFormatVersion,
    InvalidHeader,
    UnknownAssetType,
    NewerSchemaReadOnly,
    MigrationFailed,
    FieldOutOfRange,
    NonFiniteNumber,
    MissingRequiredField,
    DuplicateAssetId,
    MissingRefTarget,
    RefTypeMismatch,
    StalePathHint,
    PathOnlyRefRepaired,
    PrototypeCycle,
    PrototypeNotAllowed,
    ContainerCycle,
    MergeConflict,
    MergeIncompatible,
    ProposalStale,
    ProposalInvalid,
    AssetNotFound,
    AssetAlreadyExists,
    AssetReadOnly,
    ObjectNotFound,
    ObjectAlreadyExists,
    PathNotFound,
    InvalidOperation,
    QueueFull,
    HostAlreadyLocked,
    JournalCorrupt,
    UndoUnavailable,
    UndoConflict,
    RefCycle,
    CookIngestFailed,
    IoError,
};

[[nodiscard]] std::string_view ToString(VerityCode code) noexcept;

struct VerityDiagnostic
{
    DiagnosticSeverity Severity{ DiagnosticSeverity::Invalid };
    VerityCode Code{ VerityCode::Invalid };
    std::string Path;
    std::string Message;
};

struct RegisterResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

struct BlobWriteResult
{
    VerityCode Code{ VerityCode::Invalid };
    BlobRef Ref{};
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};

struct BlobReadResult
{
    VerityCode Code{ VerityCode::Invalid };
    std::vector<std::byte> Bytes;
    std::string Message;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == VerityCode::Success;
    }
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_VERITY_RESULT_HPP
