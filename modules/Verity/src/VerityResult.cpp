#include "verity/VerityResult.hpp"

namespace vy
{
std::string_view ToString(VerityCode code) noexcept
{
    switch (code)
    {
    case VerityCode::Invalid:
        return "Invalid";
    case VerityCode::Success:
        return "Success";
    case VerityCode::RegistryFrozen:
        return "RegistryFrozen";
    case VerityCode::DuplicateTypeName:
        return "DuplicateTypeName";
    case VerityCode::EmptyTypeName:
        return "EmptyTypeName";
    case VerityCode::EmptyShortType:
        return "EmptyShortType";
    case VerityCode::InvalidStorageKind:
        return "InvalidStorageKind";
    case VerityCode::InvalidSchemaVersion:
        return "InvalidSchemaVersion";
    case VerityCode::InvalidMigrationChain:
        return "InvalidMigrationChain";
    case VerityCode::SchemaMismatch:
        return "SchemaMismatch";
    case VerityCode::BlobInvalidDigest:
        return "BlobInvalidDigest";
    case VerityCode::BlobNotFound:
        return "BlobNotFound";
    case VerityCode::BlobSizeMismatch:
        return "BlobSizeMismatch";
    case VerityCode::BlobDigestMismatch:
        return "BlobDigestMismatch";
    case VerityCode::BlobIoError:
        return "BlobIoError";
    }

    return "Unknown";
}
} // namespace vy
