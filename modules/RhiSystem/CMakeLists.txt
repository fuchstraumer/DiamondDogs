
OPTION(RHI_SYSTEM_USE_DEBUG_INFO "Enable debug info for RHI system" ON)
OPTION(RHI_SYSTEM_VALIDATION_ENABLED "Enable validation for RHI system" ON)
OPTION(RHI_SYSTEM_DEBUG_INFO_THREAD_ID "Enable thread ID in debug info for RHI system" ON)
OPTION(RHI_SYSTEM_DEBUG_INFO_TIMESTAMPS "Enable timestamps in debug info for RHI system" ON)
OPTION(RHI_SYSTEM_DEBUG_INFO_CALLING_FN "Enable calling function name in debug info for RHI system" OFF)

# Graphics API selection - Vulkan is default
set(RHI_SYSTEM_GRAPHICS_API "Vulkan" CACHE STRING "Graphics API to use (Vulkan, DirectX12)")
set_property(CACHE RHI_SYSTEM_GRAPHICS_API PROPERTY STRINGS "Vulkan" "DirectX12")

# the plain types (RhiFlags.hpp, RhiDefines.hpp, RhiHandle.hpp, RhiTypes.hpp, GpuTiming.hpp), with no RHI: code that must
# not reach the device links this target alone. The three folders also hold headers that include Vulkan. An include path links nothing,
# so those headers stay out of reach until a source includes them
add_library(rhi_types INTERFACE)
target_include_directories(rhi_types INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/objects"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/profiling"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include")
target_link_libraries(rhi_types INTERFACE foundation)
bootstrap_assert_no_rhi(rhi_types)

if(NOT EMSCRIPTEN)
    set(RHI_CORE_HEADERS
    "include/core/DebugUtilFns.hpp"
    "include/core/ExtensionPack.hpp"
    "include/core/ExtensionWrangler.hpp"
    "include/core/RhiAssert.hpp"
    "include/core/RhiDefines.hpp"
    "include/core/RhiSystem.hpp"
    "include/core/RhiSystemStart.hpp"
    "include/core/RhiFlags.hpp"
    "include/core/RhiTypes.hpp")

set(RHI_CORE_SOURCES
    "src/core/DeviceAddressLog.cpp"
    "src/core/DeviceFaultReporter.cpp"
    "src/core/DevicePlanner.cpp"
    "src/core/ExtensionWrangler.cpp"
    "src/core/FeatureChain.cpp"
    "src/core/ExtensionPack.cpp"
    "src/core/RhiAssert.cpp"
    "src/core/RhiSystem.cpp")

set(RHI_CORE_INTERNAL_HEADERS
    "src/core/DeviceAddressLog.hpp"
    "src/core/DeviceFaultReporter.hpp"
    "src/core/DevicePlanner.hpp"
    "src/core/FeatureChain.hpp"
    "src/core/VulkanConversions.hpp")

set(RHI_OBJECT_HEADERS
    "include/objects/CommandBuffer.hpp"
    "include/objects/CommandPool.hpp"
    "include/objects/Device.hpp"
    "include/objects/Fence.hpp"
    "include/objects/GpuTimeline.hpp"
    "include/objects/Instance.hpp"
    "include/objects/Queue.hpp"
    "include/objects/QueryPool.hpp"
    "include/objects/RhiHandle.hpp"
    "include/objects/RhiResult.hpp"
    "include/objects/Semaphore.hpp")

set(RHI_OBJECT_SOURCES
    "src/objects/CommandBuffer.cpp"
    "src/objects/CommandPool.cpp"
    "src/objects/Device.cpp"
    "src/objects/Fence.cpp"
    "src/objects/GpuTimeline.cpp"
    "src/objects/Instance.cpp"
    "src/objects/Queue.cpp"
    "src/objects/QueryPool.cpp"
    "src/objects/RhiResult.cpp"
    "src/objects/Semaphore.cpp")

set(RHI_SHADER_SYSTEM_HEADERS
    "include/shaders/ExecutableStatistics.hpp"
    "include/shaders/ShaderBinaryCache.hpp"
    "include/shaders/ShaderLibrary.hpp"
    "include/shaders/ShaderProgram.hpp"
    "include/shaders/ShaderTypes.hpp")

set(RHI_SHADER_SYSTEM_SOURCES
    "src/shaders/ExecutableStatistics.cpp"
    "src/shaders/ShaderBinaryCache.cpp"
    "src/shaders/ShaderLibrary.cpp"
    "src/shaders/ShaderProgram.cpp")

set(RHI_PROFILING_HEADERS
    "include/profiling/GpuTiming.hpp"
    "include/profiling/GpuTimers.hpp")

set(RHI_PROFILING_SOURCES
    "src/profiling/GpuTimers.cpp")

ADD_MODULE(rhi_system
    "${RHI_CORE_HEADERS}" "${RHI_CORE_SOURCES}" "${RHI_CORE_INTERNAL_HEADERS}"
    "${RHI_OBJECT_HEADERS}" "${RHI_OBJECT_SOURCES}"
    "${RHI_SHADER_SYSTEM_HEADERS}" "${RHI_SHADER_SYSTEM_SOURCES}"
    "${RHI_PROFILING_HEADERS}" "${RHI_PROFILING_SOURCES}")

# GPU timers (GpuTimers.hpp) run in every build below Release: Debug and RelWithDebInfo. NDEBUG can't decide this,
# because RelWithDebInfo defines it too. PUBLIC, so every target that sees the header agrees on which classes it has
target_compile_definitions(rhi_system PUBLIC "RHI_GPU_TIMERS_ENABLED=$<IF:$<CONFIG:Release,MinSizeRel>,0,1>")

if(RHI_SYSTEM_GRAPHICS_API STREQUAL "Vulkan")
    target_link_libraries(rhi_system PUBLIC ${Vulkan_LIBRARY})
    target_include_directories(rhi_system PUBLIC ${Vulkan_INCLUDE_DIR})
    target_compile_definitions(rhi_system PUBLIC RHI_SYSTEM_USE_VULKAN_CONF)
    message(STATUS "RHI System: Using Vulkan as graphics API")
elseif(RHI_SYSTEM_GRAPHICS_API STREQUAL "DX12")
    message(FATAL_ERROR "DirectX 12 support not yet implemented")
else()
    message(FATAL_ERROR "Unknown RHI_SYSTEM_GRAPHICS_API: ${RHI_SYSTEM_GRAPHICS_API}. Supported values are Vulkan and DirectX12.")
endif()

TARGET_LINK_LIBRARIES(rhi_system PUBLIC rhi_types ${Vulkan_LIBRARY} shader_bundle lodestone::client_library lodestone::client_interface)
TARGET_INCLUDE_DIRECTORIES(rhi_system PUBLIC
    "../../third_party/json/include"
    ${Vulkan_INCLUDE_DIR}
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/objects"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/profiling"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/shaders")

source_group("Core\\include" FILES ${RHI_CORE_HEADERS})
source_group("Core\\src" FILES ${RHI_CORE_SOURCES})
source_group("Core\\src\\internal" FILES ${RHI_CORE_INTERNAL_HEADERS})
source_group("Objects\\include" FILES ${RHI_OBJECT_HEADERS})
source_group("Objects\\src" FILES ${RHI_OBJECT_SOURCES})
source_group("Shaders\\include" FILES ${RHI_SHADER_SYSTEM_HEADERS})
source_group("Shaders\\src" FILES ${RHI_SHADER_SYSTEM_SOURCES})
source_group("Profiling\\include" FILES ${RHI_PROFILING_HEADERS})
source_group("Profiling\\src" FILES ${RHI_PROFILING_SOURCES})

IF(RHI_SYSTEM_USE_DEBUG_INFO)
    TARGET_COMPILE_DEFINITIONS(rhi_system PUBLIC RHI_SYSTEM_USE_DEBUG_INFO_CONF)
ENDIF()

IF(RHI_SYSTEM_VALIDATION_ENABLED)
    TARGET_COMPILE_DEFINITIONS(rhi_system PUBLIC RHI_SYSTEM_VALIDATION_ENABLED_CONF)
ENDIF()

IF(RHI_SYSTEM_DEBUG_INFO_THREAD_ID)
    TARGET_COMPILE_DEFINITIONS(rhi_system PUBLIC RHI_SYSTEM_DEBUG_INFO_THREAD_ID_CONF)
ENDIF()

IF(RHI_SYSTEM_DEBUG_INFO_TIMESTAMPS)
    TARGET_COMPILE_DEFINITIONS(rhi_system PUBLIC RHI_SYSTEM_DEBUG_INFO_TIMESTAMPS_CONF)
ENDIF()

IF(RHI_SYSTEM_DEBUG_INFO_CALLING_FN)
    TARGET_COMPILE_DEFINITIONS(rhi_system PUBLIC RHI_SYSTEM_DEBUG_INFO_CALLING_FN_CONF)
ENDIF()

find_package(Python COMPONENTS Interpreter REQUIRED)

# Define paths for dependency tracking
set(RHI_SYSTEM_VK_XML_PATH "$ENV{VULKAN_SDK}/share/vulkan/registry/vk.xml")
set(RHI_SYSTEM_GENERATOR_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/GenerateExtensionAndFeatureHeaders.py")
set(RHI_SYSTEM_OUTPUT_HEADER "${CMAKE_CURRENT_BINARY_DIR}/GeneratedExtensionHeader.hpp")
# the (struct, member) to (sType, offset) table that device creation uses to set one feature member
set(RHI_SYSTEM_FEATURE_TABLE_HEADER "${CMAKE_CURRENT_BINARY_DIR}/GeneratedFeatureTable.hpp")

if (RHI_SYSTEM_GRAPHICS_API STREQUAL "Vulkan")
    add_custom_command(
        OUTPUT "${RHI_SYSTEM_OUTPUT_HEADER}" "${RHI_SYSTEM_FEATURE_TABLE_HEADER}"
        COMMAND "${Python_EXECUTABLE}" "${RHI_SYSTEM_GENERATOR_SCRIPT}"
                                    "-specDir=$ENV{VULKAN_SDK}" "-outputDir=${CMAKE_CURRENT_BINARY_DIR}"
        DEPENDS "${RHI_SYSTEM_VK_XML_PATH}" "$ENV{VULKAN_SDK}/Include/vulkan/vulkan_core.h" "${RHI_SYSTEM_GENERATOR_SCRIPT}"
        COMMENT "Generating extension lookup header (dependencies changed)"
        VERBATIM
    )

    set_source_files_properties("${RHI_SYSTEM_OUTPUT_HEADER}" "${RHI_SYSTEM_FEATURE_TABLE_HEADER}" PROPERTIES GENERATED TRUE)

    target_sources(rhi_system PRIVATE "${RHI_SYSTEM_OUTPUT_HEADER}" "${RHI_SYSTEM_FEATURE_TABLE_HEADER}")

    # Custom target that depends on the output file
    add_custom_target(rhi_system_generate_extension_headers
        DEPENDS "${RHI_SYSTEM_OUTPUT_HEADER}" "${RHI_SYSTEM_FEATURE_TABLE_HEADER}"
    )

    add_dependencies(rhi_system rhi_system_generate_extension_headers)

    # throw this in the modules subdir in the IDE, so it's at least not cluttering the root
    set_target_properties(rhi_system_generate_extension_headers PROPERTIES FOLDER "Generators")

    target_include_directories(rhi_system PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
endif()
endif()
