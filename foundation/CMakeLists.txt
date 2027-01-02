
set(foundation_source_files
    "include/ImageDataFormats.hpp"
    "include/Unit.hpp"
    "src/ImageDataFormats.cpp")

if(NOT EMSCRIPTEN)
    list(APPEND foundation_source_files
        "include/ImageDataFormatsVulkan.hpp"
        "src/ImageDataFormatsVulkan.cpp")
endif()

if(WIN32)
    list(APPEND foundation_source_files
        # Replaces global new/delete with mimalloc on Windows; on Linux mimalloc-static overrides via MI_OVERRIDE
        "src/miMallocOverride.cpp")
endif()

set(foundation_async_source_files
    "include/async/FrameHeap.hpp"
    "include/async/FrameNames.hpp"
    "include/async/FrameStatistics.hpp"
    "include/async/Promise.hpp"
    "include/async/Scheduler.hpp"
    "include/async/Task.hpp"
    "include/async/Timeline.hpp"
    "include/async/TimelineSource.hpp"
    "include/async/Yield.hpp"
    "src/async/FrameNames.cpp"
    "src/async/Promise.cpp"
    "src/async/Scheduler.cpp"
    "src/async/Timeline.cpp"
    "src/async/Yield.cpp")

if(EMSCRIPTEN)
    list(APPEND foundation_async_source_files "src/async/FrameHeapWeb.cpp")
else()
    # the web build has no threads by default
    list(APPEND foundation_async_source_files
        "include/async/WorkerThreads.hpp"
        "src/async/FrameHeap.cpp"
        "src/async/WorkerThreads.cpp")
endif()

set(foundation_cli_source_files
    "include/cli/CommandLine.hpp"
    "include/cli/ReflectedFlags.hpp"
    "src/cli/CommandLine.cpp")

set(foundation_content_source_files
    "include/content/ByteStreamSink.hpp"
    "include/content/BytesSink.hpp"
    "include/content/CanonicalSink.hpp"
    "include/content/Encode.hpp"
    "include/content/EncodeErased.hpp"
    "include/content/HashSink.hpp"
    "include/content/JsonDecode.hpp"
    "include/content/JsonSink.hpp"
    "include/content/JsonWriter.hpp"
    "include/content/Key.hpp"
    "include/content/RecipeKey.hpp"
    "include/content/TextSink.hpp"
    "src/content/ByteStreamSink.cpp"
    "src/content/BytesSink.cpp"
    "src/content/EncodeErased.cpp"
    "src/content/HashSink.cpp"
    "src/content/JsonDecode.cpp"
    "src/content/JsonSink.cpp"
    "src/content/JsonWriter.cpp"
    "src/content/Key.cpp"
    "src/content/RecipeKey.cpp"
    "src/content/TextSink.cpp")

if(WIN32)
    set(foundation_net_source_files
        "include/net/Socket.hpp"
        "src/net/SocketWaker.cpp"
        "src/net/SocketWin32.cpp")
elseif(UNIX AND NOT EMSCRIPTEN)
    set(foundation_net_source_files
        "include/net/Socket.hpp"
        "src/net/SocketWaker.cpp"
        "src/net/SocketPosix.cpp")
else()
    set(foundation_net_source_files)
endif()

# only a Win32 source exists today; another platform adds one source file beside it
if(WIN32)
    set(foundation_io_source_files
        "include/io/AppendFile.hpp"
        "src/io/AppendFileWin32.cpp"
        "include/io/DirectoryWatcher.hpp"
        "src/io/DirectoryWatcherWin32.cpp"
        "include/io/FileLock.hpp"
        "src/io/FileLockWin32.cpp"
        "include/io/FileStorage.hpp"
        "src/io/FileStorageWin32.cpp"
        "include/io/MappedFile.hpp"
        "src/io/MappedFileWin32.cpp"
        "include/io/UserFolders.hpp"
        "src/io/UserFoldersWin32.cpp")
    set(foundation_process_source_files
        "include/process/ChildProcess.hpp"
        "src/process/ChildProcessWin32.cpp"
        "include/process/CrashReport.hpp"
        "src/process/CrashReportWin32.cpp"
        "include/process/ProcessIdentity.hpp"
        "src/process/ProcessIdentityWin32.cpp")
elseif(UNIX AND NOT EMSCRIPTEN)
    set(foundation_io_source_files
        "include/io/AppendFile.hpp"
        "src/io/AppendFilePosix.cpp"
        "include/io/DirectoryWatcher.hpp"
        "src/io/DirectoryWatcherPosix.cpp"
        "include/io/FileLock.hpp"
        "src/io/FileLockPosix.cpp"
        "include/io/FileStorage.hpp"
        "src/io/FileStoragePosix.cpp"
        "include/io/MappedFile.hpp"
        "src/io/MappedFilePosix.cpp"
        "include/io/UserFolders.hpp"
        "src/io/UserFoldersPosix.cpp")
    set(foundation_process_source_files
        "include/process/ChildProcess.hpp"
        "src/process/ChildProcessPosix.cpp"
        "include/process/CrashReport.hpp"
        "src/process/CrashReportPosix.cpp"
        "include/process/ProcessIdentity.hpp"
        "src/process/ProcessIdentityPosix.cpp")
else()
    set(foundation_io_source_files)
    set(foundation_process_source_files)
endif()

# atomic file replacement and whole-file reads, for every platform
list(APPEND foundation_io_source_files
    "include/io/TextFile.hpp"
    "src/io/TextFile.cpp")

# another platform adds one source file beside these
set(foundation_system_source_files
    "include/system/MemoryInfo.hpp"
    "include/system/OsRandom.hpp")

if(WIN32)
    list(APPEND foundation_system_source_files
        "src/system/MemoryInfoWin32.cpp"
        "src/system/OsRandomWin32.cpp")
elseif(EMSCRIPTEN)
    list(APPEND foundation_system_source_files
        "src/system/MemoryInfoEmscripten.cpp"
        "src/system/OsRandomEmscripten.cpp")
elseif(UNIX)
    list(APPEND foundation_system_source_files
        "src/system/MemoryInfoPosix.cpp"
        "src/system/OsRandomPosix.cpp")
endif()

set(foundation_reflect_source_files
    "include/reflect/Describe.hpp"
    "include/reflect/BuildInput.hpp"
    "include/reflect/FiniteCheck.hpp"
    "include/reflect/MathReflect.hpp"
    "include/reflect/SchemaHash.hpp"
    "include/reflect/TypeInfo.hpp"
    "include/reflect/ValueAccess.hpp"
    "include/reflect/ValueTraits.hpp"
    "src/reflect/TypeInfo.cpp"
    "src/reflect/ValueAccess.cpp")

set(foundation_containers_source_files
    "include/containers/DenseHashMap.hpp"
    "include/containers/LruCache.hpp"
    "include/containers/mwsrQueue.hpp"
    "include/containers/RingAllocator.hpp"
    "include/containers/SmallVector.hpp"
    "include/containers/SpscRing.hpp")

if(NOT EMSCRIPTEN)
    set(threading_source_files
        "include/threading/atomic128.hpp"
        "include/threading/CpuTopology.hpp"
        "include/threading/CriticalSection.hpp"
        "include/threading/ExponentialBackoffSleeper.hpp"
        "include/threading/SrwLock.hpp"
        "include/threading/WakeEvent.hpp"
        "src/threading/CpuTopology.cpp"
        "src/threading/ExponentialBackoffSleeper.cpp")
    if(WIN32)
        list(APPEND threading_source_files "src/threading/atomic128.cpp")
    elseif(UNIX)
        list(APPEND threading_source_files "src/threading/unix/atomic128Posix.cpp")
    endif()
else()
    set(threading_source_files)
endif()

set(timing_source_files
    "include/timing/FrameLimiter.hpp"
    "include/timing/FramePacer.hpp"
    "include/timing/HighResolutionWait.hpp"
    "include/timing/MonotonicClock.hpp"
    "src/timing/FrameLimiter.cpp"
    "src/timing/FramePacer.cpp")

if(WIN32)
    set(threading_platform_source_files
        "src/threading/win32/CpuTopologyWin32.cpp"
        "src/threading/win32/CriticalSectionWin32.cpp"
        "src/threading/win32/SrwLockWin32.cpp"
        "src/threading/win32/WakeEventWin32.cpp")
    set(timing_platform_source_files
        "src/timing/win32/HighResolutionWaitWin32.cpp")
elseif(EMSCRIPTEN)
    set(threading_platform_source_files)
    set(timing_platform_source_files
        "src/timing/emscripten/HighResolutionWaitEmscripten.cpp")
elseif(UNIX)
    set(threading_platform_source_files
        "src/threading/unix/CpuTopologyUnix.cpp"
        # Linux stubs — not yet implemented for POSIX
        "src/threading/unix/CriticalSectionUnix.cpp"
        "src/threading/unix/SrwLockUnix.cpp"
        "src/threading/unix/WakeEventUnix.cpp")
    set(timing_platform_source_files
        "src/timing/unix/HighResolutionWaitUnix.cpp")
endif()

set(utility_source_files
    "include/utility/Delegate.hpp"
    "include/utility/EnumFlagUtils.hpp"
    "include/utility/MulticastDelegate.hpp"
    "include/utility/NearestNames.hpp"
    "include/utility/TaggedBool.hpp"
    "src/utility/NearestNames.cpp")

set(reactors_source_files
    "include/reactors/casReactor.hpp")


if(NOT EMSCRIPTEN)
    set(math_backend_source_files
        "include/math/MathBackendDX.inl"
        "include/math/QuaternionBackendDX.inl"
        "include/math/TranscendentalBackendDX.inl"
        "include/math/MathDoubleBackendAVX.inl"
        "include/math/BatchBackendAVX.inl")
elseif(EMSCRIPTEN)
    set(math_backend_source_files
        "include/math/MathBackendWASM.inl"
        "include/math/QuaternionBackendWASM.inl"
        "include/math/TranscendentalBackendWASM.inl"
        "include/math/MathDoubleBackendWASM.inl"
        "include/math/MathDoubleShared.inl"
        "include/math/BatchBackendWASM.inl")
else()
    message(FATAL_ERROR "Unsupported platform for math backend source files")
endif()

set(maths_source_files
    "include/math/Math.hpp"
    "include/math/Math.inl"
    "include/math/MathStorage.hpp"
    "include/math/MathStorage.inl"
    "include/math/ShaderHostTypes.hpp"
    "include/math/MathHashes.hpp"
    "include/math/MathPolynomials.hpp"
    "include/math/MathDouble.hpp"
    "include/math/MathDoubleBackendScalar.inl"
    "include/math/MathWide.hpp"
    "include/math/Batch.hpp"
    "include/math/Batch.inl"
    "include/math/BatchBackendScalar.inl"
    "include/math/BatchHalves.inl"
    "include/math/BatchDouble.hpp"
    "include/math/BatchDouble.inl"
    "include/math/MathBits.hpp"
    "include/math/MathBits.inl"
    ${math_backend_source_files})

source_group("foundation" FILES ${foundation_source_files})
source_group("async" FILES ${foundation_async_source_files})
source_group("cli" FILES ${foundation_cli_source_files})
source_group("content" FILES ${foundation_content_source_files})
source_group("io" FILES ${foundation_io_source_files})
source_group("net" FILES ${foundation_net_source_files})
source_group("process" FILES ${foundation_process_source_files})
source_group("reflect" FILES ${foundation_reflect_source_files})
source_group("system" FILES ${foundation_system_source_files})
source_group("containers" FILES ${foundation_containers_source_files})
source_group("threading" FILES ${threading_source_files} ${threading_platform_source_files})
source_group("timing" FILES ${timing_source_files} ${timing_platform_source_files})
source_group("utility" FILES ${utility_source_files})
source_group("reactors" FILES ${reactors_source_files})
source_group("maths" FILES ${maths_source_files})

add_library(foundation STATIC
    ${foundation_async_source_files}
    ${foundation_cli_source_files}
    ${foundation_content_source_files}
    ${foundation_io_source_files}
    ${foundation_net_source_files}
    ${foundation_process_source_files}
    ${foundation_reflect_source_files}
    ${foundation_system_source_files}
    ${foundation_source_files}
    ${foundation_containers_source_files}
    ${threading_source_files}
    ${threading_platform_source_files}
    ${timing_source_files}
    ${timing_platform_source_files}
    ${utility_source_files}
    ${reactors_source_files}
    ${maths_source_files})

target_include_directories(foundation PRIVATE
    "../third_party"
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/")

if(NOT EMSCRIPTEN)
    target_include_directories(foundation PRIVATE ${Vulkan_INCLUDE_DIR})
    target_link_libraries(foundation PUBLIC mimalloc-static)
endif()

# xxHash comes from Lodestone's checkout (see cmake/ConfigureLodestone.cmake). PRIVATE, so no header of ours shows it.
target_link_libraries(foundation PRIVATE xxHash::xxhash)

if(WIN32)
    # FrameSymbolizer reads function names with DbgHelp in every build below Release (RelWithDebInfo defines NDEBUG too,
    # so NDEBUG can't decide this)
    target_link_libraries(foundation PUBLIC dbghelp winmm ws2_32 bcrypt)
    target_compile_definitions(foundation PUBLIC "FOUNDATION_ASYNC_SYMBOLS=$<IF:$<CONFIG:Release,MinSizeRel>,0,1>")
endif()

# The frame counters cost atomics on the allocation path, so Release and MinSizeRel compile them out. NDEBUG can't decide
# this: RelWithDebInfo defines it and keeps the counters
target_compile_definitions(foundation PUBLIC "FOUNDATION_ASYNC_FRAME_STATISTICS=$<IF:$<CONFIG:Release,MinSizeRel>,0,1>")

if(UNIX AND NOT EMSCRIPTEN)
    target_link_libraries(foundation PUBLIC "dl" "pthread")
    if(NOT APPLE)
        target_link_libraries(foundation PUBLIC diamond_dogs_directxmath_headers)
    endif()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
        target_compile_options(foundation PUBLIC "-mavx2" "-mfma" "-mf16c" "-mcx16")
    endif()
    target_compile_options(foundation PUBLIC
        "-ffp-contract=off"
        $<$<CXX_COMPILER_ID:GNU>:-Wno-changes-meaning>)
    target_compile_definitions(foundation PUBLIC "NOMINMAX" "XM_AVX2_INTRINSICS_")
endif()

if(EMSCRIPTEN)
    target_compile_options(foundation PUBLIC "-msimd128")
endif()

if(MSVC)
    # make sure DirectXMath has right arch defines enabled
    target_compile_definitions(foundation PUBLIC "NOMINMAX" "XM_AVX2_INTRINSICS_")
    # SVML is a library that only cl.exe provides
    if(DIAMOND_DOGS_COMPILER_IS_CL)
        target_compile_definitions(foundation PUBLIC "_XM_SVML_INTRINSICS_")
        target_compile_options(foundation PRIVATE $<$<CONFIG:RELEASE>:/MP> $<$<CONFIG:RELWITHDEBINFO>:/MP>)
    endif()
    # Enable intrinsics in both release and relwithdebinfo, since those shouldn't have much debug info anyways
    # (And can largely affect perf)
    target_compile_options(foundation PRIVATE $<$<CONFIG:RELEASE>:/Oi> $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
    # Set standard to C++23 and enable AVX2
    set_target_properties(foundation PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
    target_compile_options(foundation PUBLIC "/arch:AVX2" "/volatile:iso")
else()
    # Set standard to C++23
    set_target_properties(foundation PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
endif()

# Put foundation in the Modules folder in the IDE, avoiding root clutter (and it is just the root module, really)
set_target_properties(foundation PROPERTIES FOLDER "Modules")

diamond_dogs_add_pch(foundation LIBRARY)