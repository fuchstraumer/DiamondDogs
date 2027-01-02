#include "threading/CriticalSection.hpp"
#include <cstddef>
#include <pthread.h>
#include <utility>

CriticalSection::CriticalSection()
{
    pthread_mutex_t* mutex = new pthread_mutex_t{};
    pthread_mutexattr_t attributes{};
    pthread_mutexattr_init(&attributes);
    pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(mutex, &attributes);
    pthread_mutexattr_destroy(&attributes);
    criticalSectionObject = mutex;
}

CriticalSection::~CriticalSection()
{
    if (criticalSectionObject != nullptr)
    {
        pthread_mutex_t* mutex = static_cast<pthread_mutex_t*>(criticalSectionObject);
        pthread_mutex_destroy(mutex);
        delete mutex;
        criticalSectionObject = nullptr;
    }
}

CriticalSection::CriticalSection(CriticalSection&& other) noexcept :
    criticalSectionObject{ std::exchange(other.criticalSectionObject, nullptr) }
{
}

CriticalSection& CriticalSection::operator=(CriticalSection&& other) noexcept
{
    if (this != &other)
    {
        if (criticalSectionObject != nullptr)
        {
            pthread_mutex_t* mutex = static_cast<pthread_mutex_t*>(criticalSectionObject);
            pthread_mutex_destroy(mutex);
            delete mutex;
        }

        criticalSectionObject = std::exchange(other.criticalSectionObject, nullptr);
    }

    return *this;
}

void CriticalSection::Lock()
{
    pthread_mutex_lock(static_cast<pthread_mutex_t*>(criticalSectionObject));
}

bool CriticalSection::TryLock()
{
    return pthread_mutex_trylock(static_cast<pthread_mutex_t*>(criticalSectionObject)) == 0;
}

void CriticalSection::Unlock()
{
    pthread_mutex_unlock(static_cast<pthread_mutex_t*>(criticalSectionObject));
}

void CriticalSection::lock()
{
    Lock();
}

bool CriticalSection::try_lock()
{
    return TryLock();
}

void CriticalSection::unlock()
{
    Unlock();
}

size_t CriticalSection::SpinCount() const noexcept
{
    return 0u;
}

void CriticalSection::SetSpinCount(const size_t new_spin_count) noexcept
{
    (void)new_spin_count;
}
