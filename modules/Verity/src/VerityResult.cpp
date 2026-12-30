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
    case VerityCode::ParseError:
        return "ParseError";
    case VerityCode::UnsupportedFormatVersion:
        return "UnsupportedFormatVersion";
    case VerityCode::InvalidHeader:
        return "InvalidHeader";
    case VerityCode::UnknownAssetType:
        return "UnknownAssetType";
    case VerityCode::NewerSchemaReadOnly:
        return "NewerSchemaReadOnly";
    case VerityCode::MigrationFailed:
        return "MigrationFailed";
    case VerityCode::FieldOutOfRange:
        return "FieldOutOfRange";
    case VerityCode::NonFiniteNumber:
        return "NonFiniteNumber";
    case VerityCode::MissingRequiredField:
        return "MissingRequiredField";
    case VerityCode::DuplicateAssetId:
        return "DuplicateAssetId";
    case VerityCode::MissingRefTarget:
        return "MissingRefTarget";
    case VerityCode::RefTypeMismatch:
        return "RefTypeMismatch";
    case VerityCode::StalePathHint:
        return "StalePathHint";
    case VerityCode::PathOnlyRefRepaired:
        return "PathOnlyRefRepaired";
    case VerityCode::PrototypeCycle:
        return "PrototypeCycle";
    case VerityCode::ContainerCycle:
        return "ContainerCycle";
    case VerityCode::MergeConflict:
        return "MergeConflict";
    case VerityCode::MergeIncompatible:
        return "MergeIncompatible";
    }

    return "Unknown";
}
} // namespace vy
