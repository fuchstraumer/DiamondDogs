# agent_engine_tools: generic Vulkan/Loom engine commands and capture/server lifecycle over agent_tools.
# agent_tools itself stays zero-RHI.
add_module(agent_engine_tools
    "${CMAKE_CURRENT_SOURCE_DIR}/include/EngineToolHost.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/EngineToolHost.cpp"
)

target_include_directories(agent_engine_tools PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(agent_engine_tools
    PUBLIC
        agent_tools
        loom_vulkan
    PRIVATE
        frame_capture
        loom_vulkan_platform
        platform_system
        rhi_resources
        rhi_system
        ${Vulkan_LIBRARY}
)
