# Pinned header-only dependencies that Windows builds obtain from the Vulkan SDK and Windows SDK.
# Included from the root CMakeLists.txt on Linux only, after find_package(Vulkan REQUIRED).

include(FetchContent)

set(DIAMOND_DOGS_VULKAN_HEADERS_TAG "vulkan-sdk-1.4.350.1" CACHE STRING
    "KhronosGroup/Vulkan-Headers and Vulkan-Utility-Libraries tag for Linux builds")
set(DIAMOND_DOGS_DIRECTXMATH_TAG "jun2026" CACHE STRING
    "microsoft/DirectXMath tag for Linux builds")

FetchContent_Declare(
    dd_vulkan_headers
    URL "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/${DIAMOND_DOGS_VULKAN_HEADERS_TAG}.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR "dd_headers_only_skip_cmake"
)

FetchContent_Declare(
    dd_vulkan_utility_libraries
    URL "https://github.com/KhronosGroup/Vulkan-Utility-Libraries/archive/refs/tags/${DIAMOND_DOGS_VULKAN_HEADERS_TAG}.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR "dd_headers_only_skip_cmake"
)

FetchContent_Declare(
    dd_directxmath
    URL "https://github.com/microsoft/DirectXMath/archive/refs/tags/${DIAMOND_DOGS_DIRECTXMATH_TAG}.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR "dd_headers_only_skip_cmake"
)

FetchContent_MakeAvailable(dd_vulkan_headers dd_vulkan_utility_libraries dd_directxmath)

# Keep Vulkan_INCLUDE_DIR as a single directory path: Lodestone's IsolatedSlang.cmake forwards it with :PATH=.
set(Vulkan_INCLUDE_DIR "${dd_vulkan_headers_SOURCE_DIR}/include" CACHE PATH
    "Pinned Vulkan 1.4 headers include directory" FORCE)
set(DIAMOND_DOGS_VULKAN_XML_PATH "${dd_vulkan_headers_SOURCE_DIR}/registry/vk.xml" CACHE FILEPATH
    "Pinned vk.xml path for RhiSystem codegen" FORCE)
set(DIAMOND_DOGS_VULKAN_CORE_HEADER "${dd_vulkan_headers_SOURCE_DIR}/include/vulkan/vulkan_core.h" CACHE FILEPATH
    "Pinned vulkan_core.h path for RhiSystem codegen" FORCE)

if(TARGET Vulkan::Vulkan)
    set_target_properties(Vulkan::Vulkan PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIR}")
endif()

add_library(diamond_dogs_vulkan_utility_headers INTERFACE)
target_include_directories(diamond_dogs_vulkan_utility_headers SYSTEM INTERFACE
    "${dd_vulkan_utility_libraries_SOURCE_DIR}/include")

add_library(diamond_dogs_directxmath_headers INTERFACE)
target_include_directories(diamond_dogs_directxmath_headers SYSTEM INTERFACE
    "${dd_directxmath_SOURCE_DIR}/Inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/linux_shims")
