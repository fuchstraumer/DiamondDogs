#pragma once
#ifndef DIAMOND_DOGS_TEST_ENV_VAR_HPP
#define DIAMOND_DOGS_TEST_ENV_VAR_HPP

namespace test_env
{
    [[nodiscard]] bool SetEnvVar(const char* name, const char* value) noexcept;
    [[nodiscard]] bool QueryEnvVarSet(const char* name, bool& is_set) noexcept;
}

#endif // !DIAMOND_DOGS_TEST_ENV_VAR_HPP
