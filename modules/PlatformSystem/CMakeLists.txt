
add_library(platform_types INTERFACE)
target_include_directories(platform_types INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(platform_types INTERFACE foundation)
set_target_properties(platform_types PROPERTIES FOLDER "Modules")
bootstrap_assert_no_rhi(platform_types)

if(NOT EMSCRIPTEN)
    ADD_MODULE(platform_system
        "include/FileDialog.hpp"
        "include/PlatformSurface.hpp"
        "include/PlatformSystem.hpp"
        "include/PlatformTypes.hpp"
        "include/Swapchain.hpp"
        "src/EdidRange.cpp"
        "src/EdidRange.hpp"
        "src/GlfwInputSource.cpp"
        "src/GlfwInputSource.hpp"
        "src/GlfwInputTranslation.cpp"
        "src/GlfwInputTranslation.hpp"
        "src/PlatformSurface.cpp"
        "src/PlatformSystem.cpp"
        "src/PlatformSystemImpl.hpp"
        "src/PlatformSystemImpl.cpp"
        "src/PlatformTypes.cpp"
        "src/ShowFileDialog.hpp"
        "src/Swapchain.cpp"
        "src/SwapchainImpl.cpp"
        "src/SwapchainImpl.hpp"
        "src/SwapchainPresent.cpp")

    target_link_libraries(platform_system PUBLIC foundation glfw ${Vulkan_LIBRARY} rhi_system platform_types)
    target_link_libraries(platform_system PRIVATE input_system)
    target_include_directories(platform_system PRIVATE ${Vulkan_INCLUDE_DIR} "../RhiSystem/include")

    if (WIN32)
        target_sources(platform_system PRIVATE "src/Win32/PlatformDisplayInfo.hpp" "src/Win32/PlatformDisplayInfo.cpp" "src/Win32/ShowFileDialog.cpp")
        target_include_directories(platform_system PRIVATE "src/Win32" "src")
        target_link_libraries(platform_system PRIVATE dxgi)
        # DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 needs the Windows 11 SDK declarations
        target_compile_definitions(platform_system PRIVATE NTDDI_VERSION=0x0A00000F)
    elseif(UNIX)
        target_sources(platform_system PRIVATE "src/Linux/PlatformDisplayInfo.hpp" "src/Linux/PlatformDisplayInfo.cpp" "src/Linux/ShowFileDialog.cpp")
        target_include_directories(platform_system PRIVATE "src/Linux" "src")
    endif()
endif()
