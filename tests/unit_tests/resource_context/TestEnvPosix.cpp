#include "TestEnv.hpp"
#include <cstdlib>

namespace test_env
{
    bool SetEnvVar(const char* name, const char* value) noexcept
    {
        if (value == nullptr || value[0] == '\0')
        {
            return ::unsetenv(name) == 0;
        }

        return ::setenv(name, value, 1) == 0;
    }

    bool QueryEnvVarSet(const char* name, bool& is_set) noexcept
    {
        const char* value = std::getenv(name);
        is_set = (value != nullptr && value[0] != '\0');
        return true;
    }
}
