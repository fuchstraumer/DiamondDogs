#include "verity/TypeRegistry.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    constexpr uint64_t k_FnvOffsetBasis = 14695981039346656037ull;
    constexpr uint64_t k_FnvPrime = 1099511628211ull;

    RegisterResult ValidateMigrations(int32_t schema_version, std::vector<JsonMigrationStep>& migrations);
} // namespace

size_t TypeRegistry::TransparentStringHash::operator()(std::string_view text) const noexcept
{
    uint64_t hash = k_FnvOffsetBasis;

    for (const char ch : text)
    {
        hash ^= static_cast<uint64_t>(static_cast<uint8_t>(ch));
        hash *= k_FnvPrime;
    }

    return static_cast<size_t>(hash);
}

bool TypeRegistry::TransparentStringEqual::operator()(std::string_view left,
                                                      std::string_view right) const noexcept
{
    return left == right;
}

void TypeRegistry::Freeze() noexcept
{
    frozen = true;
}

bool TypeRegistry::IsFrozen() const noexcept
{
    return frozen;
}

const RegisteredType* TypeRegistry::FindByName(std::string_view name) const noexcept
{
    auto iter = nameToIndex.find(name);

    if (iter == nameToIndex.end())
    {
        return nullptr;
    }

    return &types[static_cast<size_t>(iter->second)];
}

std::span<const RegisteredType> TypeRegistry::Types() const noexcept
{
    return types;
}

RegisterResult TypeRegistry::RegisterObjectType(TypeRegistrationSpec spec)
{
    RegisteredType entry{};
    entry.Name = std::move(spec.Name);
    entry.ShortType = std::move(spec.ShortType);
    entry.SchemaVersion = spec.SchemaVersion;
    entry.SchemaHash = 0u;
    entry.Storage = spec.Storage;
    entry.AllowPrototype = spec.AllowPrototype;
    entry.NonCookObjectFields = std::move(spec.NonCookObjectFields);
    entry.TypeInfo = nullptr;
    entry.Migrations = std::move(spec.Migrations);
    entry.Validator = spec.Validator;
    entry.CreateValue = nullptr;
    entry.DestroyValue = nullptr;

    return registerErased(std::move(entry));
}

RegisterResult TypeRegistry::registerErased(RegisteredType entry)
{
    if (frozen)
    {
        return RegisterResult
        {
            .Code = VerityCode::RegistryFrozen,
            .Message = "Cannot register type '" + entry.Name + "': registry is frozen.",
        };
    }

    if (entry.Name.empty())
    {
        return RegisterResult
        {
            .Code = VerityCode::EmptyTypeName,
            .Message = "Type name must not be empty.",
        };
    }

    if (entry.ShortType.empty())
    {
        return RegisterResult
        {
            .Code = VerityCode::EmptyShortType,
            .Message = "Short type name for '" + entry.Name + "' must not be empty.",
        };
    }

    if (entry.Storage != StorageKind::Leaf && entry.Storage != StorageKind::Container)
    {
        return RegisterResult
        {
            .Code = VerityCode::InvalidStorageKind,
            .Message = "StorageKind for '" + entry.Name + "' must be Leaf or Container.",
        };
    }

    if (entry.SchemaVersion < 1)
    {
        return RegisterResult
        {
            .Code = VerityCode::InvalidSchemaVersion,
            .Message = "SchemaVersion for '" + entry.Name + "' must be at least 1.",
        };
    }

    if (nameToIndex.contains(entry.Name))
    {
        return RegisterResult
        {
            .Code = VerityCode::DuplicateTypeName,
            .Message = "Type '" + entry.Name + "' is already registered.",
        };
    }

    const RegisterResult migrationCheck = ValidateMigrations(entry.SchemaVersion, entry.Migrations);

    if (!migrationCheck.Succeeded())
    {
        return migrationCheck;
    }

    const int32_t newIndex = static_cast<int32_t>(types.size());
    std::string key = entry.Name;
    types.push_back(std::move(entry));
    nameToIndex.emplace(std::move(key), newIndex);

    return RegisterResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}

namespace
{
    RegisterResult ValidateMigrations(int32_t schema_version, std::vector<JsonMigrationStep>& migrations)
    {
        const int32_t expectedCount = schema_version - 1;

        if (static_cast<int32_t>(migrations.size()) != expectedCount)
        {
            return RegisterResult
            {
                .Code = VerityCode::InvalidMigrationChain,
                .Message = "Expected " + std::to_string(expectedCount) +
                           " migration steps for schema version " + std::to_string(schema_version) +
                           ", got " + std::to_string(migrations.size()) + ".",
            };
        }

        std::ranges::sort(migrations,
                          [](const JsonMigrationStep& left, const JsonMigrationStep& right) noexcept
                          {
                              return left.FromVersion < right.FromVersion;
                          });

        for (int32_t index = 0; index < expectedCount; ++index)
        {
            const JsonMigrationStep& step = migrations[static_cast<size_t>(index)];
            const int32_t expectedFrom = index + 1;
            const int32_t expectedTo = index + 2;

            if (step.FromVersion != expectedFrom || step.ToVersion != expectedTo || step.Migrate == nullptr)
            {
                return RegisterResult
                {
                    .Code = VerityCode::InvalidMigrationChain,
                    .Message = "Invalid migration step at version " + std::to_string(expectedFrom) +
                               " -> " + std::to_string(expectedTo) + ".",
                };
            }
        }

        return RegisterResult
        {
            .Code = VerityCode::Success,
            .Message = {},
        };
    }
} // namespace
} // namespace vy
