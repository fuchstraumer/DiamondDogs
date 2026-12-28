# foundation::system: what the machine has

`MemoryInfo.hpp` answers two questions, with no elevated rights and from any thread:

- `QuerySystemMemory()`: the total RAM, the RAM that is available, and the commit limit with what is left of it.
- `QueryProcessMemory()`: the RAM that this process uses, and the private memory that it has allocated (now and at its peak).

**Budget against RAM, not against the commit limit.** The commit limit is RAM plus the page file. A machine with 32 GB of
RAM can have a limit of 100 GB, and it crawls long before that is used.

**`AvailableRamBytes` already contains what a running task has allocated so far.** Read it before you start work. If you
read it during the work and also subtract what the work will need, you count the same memory twice.

One source file per platform: `src/system/MemoryInfoWin32.cpp` and `MemoryInfoEmscripten.cpp`. On the web, the numbers
are those of the page's own heap. There is no source for Linux yet.

The free space of a disk needs nothing here: use `std::filesystem::space`.
