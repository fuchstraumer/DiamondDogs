#include "TestEnv.hpp"
#include <cstdlib>

namespace test_env
{
    bool SetEnvVar(const char* name, const char* value) noexcept
    {
        return _putenv_s(name, value) == 0;
    }

    bool QueryEnvVarSet(const char* name, bool& is_set) noexcept
    {
        size_t variableSize = 0u;
        const errno_t error = getenv_s(&variableSize, nullptr, 0u, name);
        is_set = (error == 0 && variableSize != 0u);
        return error == 0;
    }
}
