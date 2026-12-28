#include "threading/SrwLock.hpp"

// todo-ship: Linux/POSIX stub. Implement SrwLock with pthread_rwlock_t before enabling Linux builds.

SrwLock::SrwLock() = default;

SrwLock::~SrwLock() = default;

SrwLock::SrwLock(SrwLock&& other) noexcept :
    srwLockPtr{ other.srwLockPtr }
{
    other.srwLockPtr = nullptr;
}

SrwLock& SrwLock::operator=(SrwLock&& other) noexcept
{
    if (this != &other)
    {
        srwLockPtr = other.srwLockPtr;
        other.srwLockPtr = nullptr;
    }

    return *this;
}

void SrwLock::lock_exclusive()
{
}

void SrwLock::lock_shared()
{
}

bool SrwLock::try_lock_exclusive()
{
    return false;
}

bool SrwLock::try_lock_shared()
{
    return false;
}

void SrwLock::unlock_exclusive()
{
}

void SrwLock::unlock_shared()
{
}
