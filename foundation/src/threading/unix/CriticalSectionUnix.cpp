#include "threading/CriticalSection.hpp"
#include <cstddef>

// todo-ship: Linux/POSIX stub. Implement CriticalSection with pthread_mutex_t before enabling Linux builds.

CriticalSection::CriticalSection() = default;

CriticalSection::~CriticalSection() = default;

CriticalSection::CriticalSection(CriticalSection&& other) noexcept :
    criticalSectionObject{ other.criticalSectionObject }
{
    other.criticalSectionObject = nullptr;
}

CriticalSection& CriticalSection::operator=(CriticalSection&& other) noexcept
{
    if (this != &other)
    {
        criticalSectionObject = other.criticalSectionObject;
        other.criticalSectionObject = nullptr;
    }

    return *this;
}

void CriticalSection::Lock()
{
}

bool CriticalSection::TryLock()
{
    return false;
}

void CriticalSection::Unlock()
{
}

void CriticalSection::lock()
{
}

bool CriticalSection::try_lock()
{
    return false;
}

void CriticalSection::unlock()
{
}

size_t CriticalSection::SpinCount() const noexcept
{
    return 0u;
}

void CriticalSection::SetSpinCount(const size_t new_spin_count) noexcept
{
    (void)new_spin_count;
}
