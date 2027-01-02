#include "TestEnv.hpp"
#include <cstdlib>

namespace test_env
{
    bool SetEnvVar(const char* name, const char* value) noexcept
    {
        return _putenv_s(name, value) == 0;
    }
}
