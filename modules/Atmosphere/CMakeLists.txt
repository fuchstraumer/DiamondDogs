# Hillaire (2020) planetary atmosphere Loom subgraph (Transmittance, MultiScatter, SkyView, AerialPerspective,
# and L2 sky irradiance SH in AP1).
set(ATMOSPHERE_SHADER_MODULE "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/HillaireAtmosphere.slang"
    CACHE INTERNAL "The HillaireAtmosphere Slang module")

lodestone_add_shader_cook(atmosphere_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME Atmosphere
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    INCLUDE_DIRS ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS}
    MODULES "${ATMOSPHERE_SHADER_MODULE}")
add_dependencies(atmosphere_shaders color_pipe_shader_data)
set_target_properties(atmosphere_shaders PROPERTIES FOLDER "Modules")

diamond_dogs_register_shader_modules(
    MODULES "${ATMOSPHERE_SHADER_MODULE}"
    INCLUDE_DIRS ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS}
    DEPENDS color_pipe_shader_data)

ADD_MODULE(atmosphere_loom
    "include/AtmosphereLoom.hpp"
    "src/AtmosphereLoom.cpp")

target_include_directories(atmosphere_loom PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked")
target_link_libraries(atmosphere_loom PUBLIC loom_vulkan lodestone::client_library)
add_dependencies(atmosphere_loom atmosphere_shaders)
