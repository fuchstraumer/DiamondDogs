#include "threading/SrwLock.hpp"
#include <pthread.h>
#include <utility>

SrwLock::SrwLock()
{
    pthread_rwlock_t* rwlock = new pthread_rwlock_t{};
    pthread_rwlock_init(rwlock, nullptr);
    srwLockPtr = rwlock;
}

SrwLock::~SrwLock()
{
    if (srwLockPtr != nullptr)
    {
        pthread_rwlock_t* rwlock = static_cast<pthread_rwlock_t*>(srwLockPtr);
        pthread_rwlock_destroy(rwlock);
        delete rwlock;
        srwLockPtr = nullptr;
    }
}

SrwLock::SrwLock(SrwLock&& other) noexcept :
    srwLockPtr{ std::exchange(other.srwLockPtr, nullptr) }
{
}

SrwLock& SrwLock::operator=(SrwLock&& other) noexcept
{
    if (this != &other)
    {
        if (srwLockPtr != nullptr)
        {
            pthread_rwlock_t* rwlock = static_cast<pthread_rwlock_t*>(srwLockPtr);
            pthread_rwlock_destroy(rwlock);
            delete rwlock;
        }

        srwLockPtr = std::exchange(other.srwLockPtr, nullptr);
    }

    return *this;
}

void SrwLock::lock_exclusive()
{
    pthread_rwlock_wrlock(static_cast<pthread_rwlock_t*>(srwLockPtr));
}

void SrwLock::lock_shared()
{
    pthread_rwlock_rdlock(static_cast<pthread_rwlock_t*>(srwLockPtr));
}

bool SrwLock::try_lock_exclusive()
{
    return pthread_rwlock_trywrlock(static_cast<pthread_rwlock_t*>(srwLockPtr)) == 0;
}

bool SrwLock::try_lock_shared()
{
    return pthread_rwlock_tryrdlock(static_cast<pthread_rwlock_t*>(srwLockPtr)) == 0;
}

void SrwLock::unlock_exclusive()
{
    pthread_rwlock_unlock(static_cast<pthread_rwlock_t*>(srwLockPtr));
}

void SrwLock::unlock_shared()
{
    pthread_rwlock_unlock(static_cast<pthread_rwlock_t*>(srwLockPtr));
}
