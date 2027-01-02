CMAKE_MINIMUM_REQUIRED(VERSION 3.10)

# Stop before project() when cl.exe is requested without vcvars64.bat on PATH. If project() runs and
# fails compiler detection, CMake still writes empty CMAKE_{C,CXX}_FLAGS* entries into CMakeCache.txt;
# a later configure with vcvars64.bat then succeeds with those empty entries intact, silently dropping
# /MDd, /MD, /Zi, and /O2.
if(CMAKE_HOST_WIN32 AND NOT EMSCRIPTEN AND CMAKE_CXX_COMPILER MATCHES "^[Cc][Ll](\\.[Ee][Xx][Ee])?$")
    find_program(_dd_cl_probe NAMES "${CMAKE_CXX_COMPILER}" NO_CACHE)
    if(NOT _dd_cl_probe)
        message(FATAL_ERROR
            "cl.exe is not on PATH. Run cmake from a Visual Studio 18 x64 developer shell (vcvars64.bat). "
            "Stopping before project() so CMake does not write empty CMAKE_*_FLAGS* entries into CMakeCache.txt.")
    endif()
    unset(_dd_cl_probe)
endif()

PROJECT(DiamondDogs)
# and turquoise days...

if(MSVC AND NOT EMSCRIPTEN)
    if(CMAKE_CXX_FLAGS_DEBUG STREQUAL "" OR CMAKE_CXX_FLAGS_RELEASE STREQUAL ""
       OR CMAKE_C_FLAGS_DEBUG STREQUAL "" OR CMAKE_C_FLAGS_RELEASE STREQUAL "")
        message(FATAL_ERROR
            "CMAKE_C/CXX_FLAGS_DEBUG or CMAKE_C/CXX_FLAGS_RELEASE is empty in CMakeCache.txt. "
            "This happens when an earlier configure failed without vcvars64.bat and left empty flag entries "
            "in the cache, which switches cl.exe to /MT (breaking SPIRV-Tools and mimalloc linking) and drops "
            "/Zi and /O2. Re-run configure with --fresh from a Visual Studio 18 x64 developer shell (vcvars64.bat).")
    endif()
endif()

# clangd reads compile_commands.json. Set it here too, so a configure without a preset still writes it
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# MSVC is also true for clang-cl, which takes the same flags but has no /MP and no SVML library. Test
# DIAMOND_DOGS_COMPILER_IS_CL for those two, and MSVC for everything cl-style.
# clang-cl ignores /JMC without debug info, and warns about it, so it goes only where /Zi is.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    SET(DIAMOND_DOGS_COMPILER_IS_CL ON)
else()
    SET(DIAMOND_DOGS_COMPILER_IS_CL OFF)
endif()

if(MSVC)
    SET(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /Zi /Oi /Gy /Ob3")
    SET(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} /JMC /Gy")
    SET(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} /JMC /Gy")
    SET(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /EHsc /bigobj")
    if(DIAMOND_DOGS_COMPILER_IS_CL)
        SET(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /MP")
    endif()

    # Profile: Release code generation, no /JMC, and a PDB (/DEBUG) so a sampling profiler can name functions.
    # Its $<CONFIG:Release,MinSizeRel> switches take the other side, so GPU timers and boot timings stay on.
    SET(CMAKE_CXX_FLAGS_PROFILE "${CMAKE_CXX_FLAGS_RELEASE}")
    SET(CMAKE_C_FLAGS_PROFILE "${CMAKE_C_FLAGS_RELEASE} /Zi")
    SET(CMAKE_EXE_LINKER_FLAGS_PROFILE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /DEBUG /OPT:REF /OPT:ICF")
    SET(CMAKE_SHARED_LINKER_FLAGS_PROFILE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /DEBUG /OPT:REF /OPT:ICF")
    SET(CMAKE_MODULE_LINKER_FLAGS_PROFILE "${CMAKE_MODULE_LINKER_FLAGS_RELEASE} /DEBUG /OPT:REF /OPT:ICF")
    SET(CMAKE_STATIC_LINKER_FLAGS_PROFILE "${CMAKE_STATIC_LINKER_FLAGS_RELEASE}")
    SET(CMAKE_MAP_IMPORTED_CONFIG_PROFILE "Release;RelWithDebInfo;")
endif()

if(EMSCRIPTEN)
    # Dawn first: the flags below apply only to directories added after them
    include(cmake/ConfigureDawn.cmake)
    option(DIAMOND_DOGS_WEB_THREADS "Enable pthreads and SharedArrayBuffer in Emscripten builds" OFF)
    add_compile_options(-fno-exceptions -fno-rtti -msimd128
        "$<$<CONFIG:Debug>:-O0;-g>"
        "$<$<CONFIG:RelWithDebInfo>:-O2;-g2>"
        "$<$<CONFIG:Release>:-O3;-flto>"
        "$<$<CONFIG:MinSizeRel>:-Oz;-flto>")
    add_compile_definitions(JSON_NOEXCEPTION)
    add_link_options(-sDISABLE_EXCEPTION_CATCHING=1 -sSUPPORT_LONGJMP=0 -sALLOW_MEMORY_GROWTH=1
        "$<$<CONFIG:Debug>:-g;-sASSERTIONS=2;-sSTACK_OVERFLOW_CHECK=2>"
        "$<$<CONFIG:RelWithDebInfo>:-O2;-g2;-sASSERTIONS=0>"
        "$<$<CONFIG:Release>:-O3;-flto;-g0;-sASSERTIONS=0;-sSTACK_OVERFLOW_CHECK=0;--closure=1>"
        "$<$<CONFIG:MinSizeRel>:-Oz;-flto;-g0;-sASSERTIONS=0;-sSTACK_OVERFLOW_CHECK=0;--closure=1;-sMALLOC=emmalloc>")
    if(DIAMOND_DOGS_WEB_THREADS)
        add_compile_options(-pthread)
        add_link_options(-pthread -sPTHREAD_POOL_SIZE=4 -sMAXIMUM_MEMORY=512MB)
    endif()
endif()

# Generate header with source tree paths for tests
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SourcePaths.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/SourcePaths.hpp"
    @ONLY
)

if(NOT EMSCRIPTEN)
    FIND_PACKAGE(Vulkan REQUIRED)
    if(UNIX AND NOT APPLE)
        include(cmake/ConfigureLinuxDeps.cmake)
    endif()
endif()

# mimalloc: our checkout (third_party/mimalloc) is the only allocator that DiamondDogs executables link. These options
# go first because the cache entries decide how the mimalloc-static target is built
SET(MI_BUILD_OBJECT OFF CACHE BOOL "Build object library")
SET(MI_BUILD_SHARED OFF CACHE BOOL "Build shared library")
SET(MI_BUILD_TESTS OFF CACHE BOOL "Build test executables")
SET(MI_WIN_REDIRECT OFF CACHE BOOL "Use redirection module ('mimalloc-redirect') on Windows if compiling mimalloc as a DLL")

# Precompiled headers for our own targets (never for third_party): see cmake/DiamondDogsPch.cmake
include(cmake/DiamondDogsPch.cmake)

# Lodestone: the shader cooker, the manifest client, and the Slang compiler target
include(cmake/ConfigureLodestone.cmake)
# One shader bundle per application: modules register their shaders, applications cook them together
include(cmake/DiamondDogsShaderModules.cmake)

# Lodestone builds Slang in its own tree, so no other project defines mimalloc-static in this build. If one does, two
# allocators would override new and delete in one process.
if(NOT EMSCRIPTEN)
    if (TARGET mimalloc-static)
        get_target_property(mimallocSourceDir mimalloc-static SOURCE_DIR)
        message(FATAL_ERROR
            "mimalloc-static is already defined (source directory: ${mimallocSourceDir}). DiamondDogs adds its own "
            "third_party/mimalloc, and only one mimalloc-static can exist. Find the project that adds it (Lodestone's Slang "
            "build does that when LODESTONE_ISOLATE_SLANG is OFF) and stop it.")
    endif()
    add_subdirectory(third_party/mimalloc)
    set_target_properties(mimalloc-static PROPERTIES FOLDER "third_party")

    add_subdirectory(third_party/vma)
endif()

add_subdirectory(third_party/entt)
if(NOT EMSCRIPTEN)
    SET(GLI_TEST_ENABLE OFF CACHE BOOL "Build unit tests")
    # gli asks for CMake 3.1, and CMake 4 removed compatibility with anything below 3.5
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    add_subdirectory(third_party/gli)
    unset(CMAKE_POLICY_VERSION_MINIMUM)
    set_target_properties(gli PROPERTIES FOLDER "third_party")
    set_target_properties(gli_dummy PROPERTIES FOLDER "third_party")

    SET(GLFW_BUILD_DOCS OFF CACHE BOOL "Build the GLFW documentation")
    SET(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "Build the GLFW example programs")
    SET(GLFW_BUILD_TESTS OFF CACHE BOOL "Build the GLFW test programs")
    set(GLFW_LIBRARY_TYPE "STATIC" CACHE STRING "Library type override for GLFW (SHARED, STATIC, OBJECT, or empty to follow BUILD_SHARED_LIBS)")
    add_subdirectory(third_party/glfw)
    if(UNIX)
        target_compile_definitions(glfw INTERFACE GLFW_INCLUDE_NONE)
    endif()
    set_target_properties(glfw PROPERTIES FOLDER "third_party")

    # FreeType 2.13.3 (FreeType License): imgui_freetype rasterizes the editor fonts with hinting. Only TTF and OTF
    # faces are read, so every optional dependency is off. FT_DISABLE_* keeps find_package from picking up a system
    # zlib or libpng that differs per machine
    set(FT_DISABLE_ZLIB ON CACHE BOOL "FreeType without zlib")
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "FreeType without bzip2")
    set(FT_DISABLE_PNG ON CACHE BOOL "FreeType without libpng")
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "FreeType without HarfBuzz")
    set(FT_DISABLE_BROTLI ON CACHE BOOL "FreeType without Brotli")
    set(SKIP_INSTALL_ALL ON CACHE BOOL "No FreeType install rules")
    add_subdirectory(third_party/freetype)
    set_target_properties(freetype PROPERTIES FOLDER "third_party")
endif()

# fpng (Rich Geldreich, public domain under the Unlicense): FrameCapture's PNG writer. We keep only fpng.cpp, fpng.h
# and the README from the upstream repository. The SSE 4.1 and PCLMUL path is chosen at run time, but GCC and Clang
# need the target flags to compile those intrinsics. cl.exe compiles them without flags.
add_library(fpng STATIC third_party/fpng/src/fpng.cpp)
target_include_directories(fpng INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fpng/src")
if(NOT DIAMOND_DOGS_COMPILER_IS_CL AND NOT EMSCRIPTEN AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
    target_compile_options(fpng PRIVATE -msse4.1 -mpclmul)
endif()
set_target_properties(fpng PROPERTIES FOLDER "third_party")

# miniaudio 0.11.26 (David Reid, public domain or MIT-0): the sound device and the mixer of modules/Audio. Its
# definitions change its struct layouts, so they are PUBLIC. No C_STANDARD here: miniaudio warns against -std=c* on
# Emscripten. Only WASAPI is on, because the other Windows backends include a silent null device that hides a failure.
if(NOT EMSCRIPTEN)
    add_library(miniaudio STATIC third_party/miniaudio/miniaudio.c)
    target_include_directories(miniaudio SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio")
    target_compile_definitions(miniaudio PUBLIC MA_NO_RESOURCE_MANAGER MA_NO_ENCODING)
    if(WIN32)
        target_compile_definitions(miniaudio PUBLIC MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI)
    endif()
    set_target_properties(miniaudio PROPERTIES FOLDER "third_party")
endif()

# BLAKE3 (the BLAKE3 team, CC0 1.0 or Apache 2.0): the content hash of Verity. Only the C library is built. The SIMD
# files are C intrinsics, each compiled with its own target flags, and the dispatcher picks one at run time. We skip
# the assembly files so that clang-cl and cl.exe share one path.
if(NOT EMSCRIPTEN)
    set(blake3_source_files
        third_party/blake3/c/blake3.c
        third_party/blake3/c/blake3_dispatch.c
        third_party/blake3/c/blake3_portable.c)
    add_library(blake3 STATIC ${blake3_source_files})
    target_include_directories(blake3 SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/blake3/c")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
        target_sources(blake3 PRIVATE
            third_party/blake3/c/blake3_sse2.c
            third_party/blake3/c/blake3_sse41.c
            third_party/blake3/c/blake3_avx2.c
            third_party/blake3/c/blake3_avx512.c)
        if(MSVC AND DIAMOND_DOGS_COMPILER_IS_CL)
            set_source_files_properties(third_party/blake3/c/blake3_sse2.c PROPERTIES COMPILE_OPTIONS "/arch:SSE2")
            set_source_files_properties(third_party/blake3/c/blake3_sse41.c PROPERTIES COMPILE_OPTIONS "/arch:AVX")
            set_source_files_properties(third_party/blake3/c/blake3_avx2.c PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
            set_source_files_properties(third_party/blake3/c/blake3_avx512.c PROPERTIES COMPILE_OPTIONS "/arch:AVX512")
        else()
            set_source_files_properties(third_party/blake3/c/blake3_sse2.c PROPERTIES COMPILE_OPTIONS "-msse2")
            set_source_files_properties(third_party/blake3/c/blake3_sse41.c PROPERTIES COMPILE_OPTIONS "-msse4.1")
            set_source_files_properties(third_party/blake3/c/blake3_avx2.c PROPERTIES COMPILE_OPTIONS "-mavx2")
            set_source_files_properties(third_party/blake3/c/blake3_avx512.c PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512vl")
        endif()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|AARCH64|arm64|ARM64)$")
        target_sources(blake3 PRIVATE third_party/blake3/c/blake3_neon.c)
        target_compile_definitions(blake3 PRIVATE BLAKE3_USE_NEON=1)
    else()
        target_compile_definitions(blake3 PRIVATE BLAKE3_USE_NEON=0 BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512)
    endif()
    set_target_properties(blake3 PROPERTIES FOLDER "third_party")
endif()

# SQLite 3.55.0 amalgamation (public domain): the Verity index database. Warnings are off for this target only,
# because the amalgamation is not ours to fix.
if(NOT EMSCRIPTEN)
    add_library(sqlite3 STATIC third_party/sqlite3/sqlite3.c)
    target_include_directories(sqlite3 SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite3")
    target_compile_definitions(sqlite3 PUBLIC
        SQLITE_ENABLE_FTS5
        SQLITE_THREADSAFE=1
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_DEFAULT_FOREIGN_KEYS=1)
    if(MSVC AND DIAMOND_DOGS_COMPILER_IS_CL)
        target_compile_options(sqlite3 PRIVATE /w)
    else()
        target_compile_options(sqlite3 PRIVATE -w)
    endif()
    set_target_properties(sqlite3 PROPERTIES FOLDER "third_party")
endif()
# Foundation is core functionality that wouldn't make sense to put into modules:
# Threading primitives, utilities, exception helpers, containers, etc
# Also our building block reactor objects, used to build higher-level systems
ADD_SUBDIRECTORY(foundation)
ADD_SUBDIRECTORY(modules)
if(NOT EMSCRIPTEN)
    ADD_SUBDIRECTORY(applications)
endif()

# Configure Google Test for unit testing
include(FetchContent)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/52eb8108c5bdec04579160ae17225d66034bd723.zip
)
# For Windows: Prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# Enable testing and add test directories
enable_testing()

set_target_properties(gtest PROPERTIES FOLDER "Tests/Gtest")
set_target_properties(gtest_main PROPERTIES FOLDER "Tests/Gtest")
set_target_properties(gmock PROPERTIES FOLDER "Tests/Gtest")
set_target_properties(gmock_main PROPERTIES FOLDER "Tests/Gtest")

ADD_SUBDIRECTORY(tests/unit_tests)
if(EMSCRIPTEN)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuTriangleTest)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuLoomComputeTest)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuLoomImageTest)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuLoomDrawTest)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuResourceContextTest)
    ADD_SUBDIRECTORY(tests/integration_tests/WebGpuBootTest)
else()
    ADD_SUBDIRECTORY(tests/integration_tests)
endif()
