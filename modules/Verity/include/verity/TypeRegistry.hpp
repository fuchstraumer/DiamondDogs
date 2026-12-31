#pragma once
#ifndef DIAMOND_DOGS_VERITY_TYPE_REGISTRY_HPP
#define DIAMOND_DOGS_VERITY_TYPE_REGISTRY_HPP
#include "containers/DenseHashMap.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/VerityResult.hpp"
#include <concepts>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy
{
using JsonMigrationFn = bool (*)(std::string& json_data, std::string& error_message);

struct JsonMigrationStep
{
    int32_t FromVersion{ 0 };
    int32_t ToVersion{ 0 };
    JsonMigrationFn Migrate{ nullptr };
};

using TypeValidatorFn = void (*)(const void* value, std::vector<VerityDiagnostic>& diagnostics);
using ValueCreateFn = void* (*)();
using ValueDestroyFn = void (*)(void* value) noexcept;

struct TypeRegistrationSpec
{
    std::string Name;
    std::string ShortType;
    int32_t SchemaVersion{ 1 };
    StorageKind Storage{ StorageKind::Invalid };
    bool AllowPrototype{ true };
    std::vector<std::string> NonCookObjectFields;
    std::vector<JsonMigrationStep> Migrations;
    TypeValidatorFn Validator{ nullptr };
};

struct RegisteredType
{
    std::string Name;
    std::string ShortType;
    int32_t SchemaVersion{ 0 };
    uint64_t SchemaHash{ 0 };
    StorageKind Storage{ StorageKind::Invalid };
    bool AllowPrototype{ true };
    std::vector<std::string> NonCookObjectFields;
    const foundation::reflect::TypeInfo* TypeInfo{ nullptr };
    std::vector<JsonMigrationStep> Migrations;
    TypeValidatorFn Validator{ nullptr };
    ValueCreateFn CreateValue{ nullptr };
    ValueDestroyFn DestroyValue{ nullptr };
};

/** @brief Registry of authored Verity asset types, their schemas, migrations, and validators. */
class TypeRegistry
{
public:
    /** @brief Registers a described type and enforces a compile-time schema hash match. */
    template<foundation::reflect::DescribedStruct T, uint64_t ExpectedSchemaHash>
    [[nodiscard]] RegisterResult Register(TypeRegistrationSpec spec)
    {
        static_assert(foundation::reflect::SchemaHash<T>() == ExpectedSchemaHash,
                      "Verity type schema hash changed; bump SchemaVersion, add a migration step, "
                      "and update ExpectedSchemaHash.");
        static_assert(std::default_initializable<T>,
                      "Registered Verity type must be default-constructible.");

        RegisteredType entry{};
        entry.Name = std::move(spec.Name);
        entry.ShortType = std::move(spec.ShortType);
        entry.SchemaVersion = spec.SchemaVersion;
        entry.SchemaHash = ExpectedSchemaHash;
        entry.Storage = spec.Storage;
        entry.AllowPrototype = spec.AllowPrototype;
        entry.NonCookObjectFields = std::move(spec.NonCookObjectFields);
        entry.TypeInfo = &foundation::reflect::GetTypeInfo<T>();
        entry.Migrations = std::move(spec.Migrations);
        entry.Validator = spec.Validator;
        entry.CreateValue = &createValueOf<T>;
        entry.DestroyValue = &destroyValueOf<T>;

        return registerErased(std::move(entry));
    }

    /** @brief Registers a dynamic object-map asset type (no fixed C++ TypeInfo, e.g. noise.Graph).
     *  ReadAssetDocument skips typed struct decode and preserves the canonical data JSON. */
    [[nodiscard]] RegisterResult RegisterObjectType(TypeRegistrationSpec spec);

    /** @brief Freezes the registry so subsequent Register calls fail. */
    void Freeze() noexcept;

    /** @brief Returns true after Freeze() has been called. */
    [[nodiscard]] bool IsFrozen() const noexcept;

    /** @brief Returns the registered type with an exact name match, or null if absent. */
    [[nodiscard]] const RegisteredType* FindByName(std::string_view name) const noexcept;

    /** @brief Returns all registered types in registration order. */
    [[nodiscard]] std::span<const RegisteredType> Types() const noexcept;

private:
    struct TransparentStringHash
    {
        using is_transparent = void;

        [[nodiscard]] size_t operator()(std::string_view text) const noexcept;
    };

    struct TransparentStringEqual
    {
        using is_transparent = void;

        [[nodiscard]] bool operator()(std::string_view left, std::string_view right) const noexcept;
    };

    template<typename T>
    static void* createValueOf()
    {
        return new T{};
    }

    template<typename T>
    static void destroyValueOf(void* value) noexcept
    {
        delete static_cast<T*>(value);
    }

    [[nodiscard]] RegisterResult registerErased(RegisteredType entry);

    std::vector<RegisteredType> types;
    foundation::DenseHashMap<std::string, int32_t, TransparentStringHash, TransparentStringEqual>
        nameToIndex;
    bool frozen{ false };
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_TYPE_REGISTRY_HPP
