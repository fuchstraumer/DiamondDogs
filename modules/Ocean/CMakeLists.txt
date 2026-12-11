# Core ocean subsystem: FFT wave simulation, SeaState, FoamMaterial, CPU frame data, and Loom subgraphs
# (OceanSimulationLoom, SeaStateMaskLoom, CdlodLoom, SurfaceLoom).
set(OCEAN_FFT_SHADER_DIR "${PROJECT_SOURCE_DIR}/assets/shaders/compute/Ocean")

find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c "import numpy, yaml"
    RESULT_VARIABLE OCEAN_FFT_PYTHON_MODULES_MISSING
    OUTPUT_QUIET ERROR_QUIET)
if (OCEAN_FFT_PYTHON_MODULES_MISSING)
    message(FATAL_ERROR "Ocean: ${Python3_EXECUTABLE} needs numpy and pyyaml for assets/scripts/ocean_fft_support.py "
                        "(\"${Python3_EXECUTABLE}\" -m pip install --user numpy pyyaml)")
endif()

set(OCEAN_FFT_SCRIPT_DIR "${PROJECT_SOURCE_DIR}/assets/scripts")
set(OCEAN_FFT_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated"
    CACHE INTERNAL "Generated C++ LUT sources for Ocean")
set(OCEAN_FFT_GENERATED_SHADER_DIR "${CMAKE_BINARY_DIR}/generated/shaders/Ocean"
    CACHE INTERNAL "The folder of OceanFftGenerated.slang, which is written at build time")
set(OCEAN_FFT_GENERATED_SOURCES
    "${OCEAN_FFT_GENERATED_DIR}/DonelanBannerNormLUT.cpp"
    "${OCEAN_FFT_GENERATED_DIR}/DonelanBannerNormLUT.hpp"
    "${OCEAN_FFT_GENERATED_DIR}/SinCosLUT.cpp"
    "${OCEAN_FFT_GENERATED_DIR}/SinCosLUT.hpp"
    "${OCEAN_FFT_GENERATED_DIR}/OceanFftCascades.cpp"
    "${OCEAN_FFT_GENERATED_DIR}/OceanFftCascades.hpp"
    CACHE INTERNAL "Generated LUT C++ sources for Ocean")
set(OCEAN_FFT_SUPPORT_STAMP "${OCEAN_FFT_GENERATED_DIR}/ocean_fft_support.stamp")

add_custom_command(
    OUTPUT "${OCEAN_FFT_SUPPORT_STAMP}"
    BYPRODUCTS ${OCEAN_FFT_GENERATED_SOURCES} "${OCEAN_FFT_GENERATED_SHADER_DIR}/OceanFftGenerated.slang"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${OCEAN_FFT_GENERATED_SHADER_DIR}"
    COMMAND Python3::Interpreter "${OCEAN_FFT_SCRIPT_DIR}/ocean_fft_support.py"
        --config "${OCEAN_FFT_SCRIPT_DIR}/OceanFftConfig.yaml"
        --lut_dir "${OCEAN_FFT_GENERATED_DIR}"
        --shader_dir "${OCEAN_FFT_GENERATED_SHADER_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${OCEAN_FFT_SUPPORT_STAMP}"
    DEPENDS "${OCEAN_FFT_SCRIPT_DIR}/ocean_fft_support.py" "${OCEAN_FFT_SCRIPT_DIR}/OceanFftConfig.yaml"
    COMMENT "Generating the Ocean spreading fits and LUTs"
    VERBATIM)
add_custom_target(ocean_fft_support_data DEPENDS "${OCEAN_FFT_SUPPORT_STAMP}")
set_target_properties(ocean_fft_support_data PROPERTIES FOLDER "Modules")

set(OCEAN_FFT_TEXTURE_PYTHON "${Python3_EXECUTABLE}" CACHE FILEPATH
    "Python with Pillow and numpy, which runs assets/scripts/texture_pack.py")
execute_process(
    COMMAND "${OCEAN_FFT_TEXTURE_PYTHON}" -c "import PIL, numpy"
    RESULT_VARIABLE OCEAN_FFT_TEXTURE_PYTHON_MODULES_MISSING
    OUTPUT_QUIET ERROR_QUIET)
if (OCEAN_FFT_TEXTURE_PYTHON_MODULES_MISSING)
    message(FATAL_ERROR "Ocean: OCEAN_FFT_TEXTURE_PYTHON (${OCEAN_FFT_TEXTURE_PYTHON}) needs Pillow and numpy for "
                        "assets/scripts/texture_pack.py. Install them, or set the variable to a Python that has them, "
                        "for example -DOCEAN_FFT_TEXTURE_PYTHON=C:/Python313/python.exe")
endif()

set(OCEAN_FFT_FOAM_MATERIAL_NAME "Foam002")
set(OCEAN_FFT_FOAM_SOURCE_DIR "${PROJECT_SOURCE_DIR}/assets/textures/${OCEAN_FFT_FOAM_MATERIAL_NAME}")
set(OCEAN_FFT_FOAM_DIR "${CMAKE_CURRENT_BINARY_DIR}/foam")
set(OCEAN_FFT_FOAM_FILES
    "${OCEAN_FFT_FOAM_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_Surface.ktx"
    "${OCEAN_FFT_FOAM_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_Normal.ktx"
    "${OCEAN_FFT_FOAM_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_Material.json"
    CACHE INTERNAL "Packed foam texture files")
add_custom_command(
    OUTPUT ${OCEAN_FFT_FOAM_FILES}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${OCEAN_FFT_FOAM_DIR}"
    COMMAND "${OCEAN_FFT_TEXTURE_PYTHON}" "${OCEAN_FFT_SCRIPT_DIR}/texture_pack.py"
        --mode monochrome "${OCEAN_FFT_FOAM_SOURCE_DIR}" "${OCEAN_FFT_FOAM_MATERIAL_NAME}" "${OCEAN_FFT_FOAM_DIR}" 1024
    DEPENDS "${OCEAN_FFT_SCRIPT_DIR}/texture_pack.py"
        "${OCEAN_FFT_FOAM_SOURCE_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_4K_Color.jpg"
        "${OCEAN_FFT_FOAM_SOURCE_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_4K_Opacity.jpg"
        "${OCEAN_FFT_FOAM_SOURCE_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_4K_Displacement.jpg"
        "${OCEAN_FFT_FOAM_SOURCE_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_4K_Roughness.jpg"
        "${OCEAN_FFT_FOAM_SOURCE_DIR}/${OCEAN_FFT_FOAM_MATERIAL_NAME}_4K_NormalGL.jpg"
    COMMENT "Packing the ${OCEAN_FFT_FOAM_MATERIAL_NAME} foam textures"
    VERBATIM)
add_custom_target(ocean_fft_foam_textures DEPENDS ${OCEAN_FFT_FOAM_FILES})
set_target_properties(ocean_fft_foam_textures PROPERTIES FOLDER "Modules")

set(OCEAN_FFT_SEABED_MATERIAL_NAME "Ground095A")
set(OCEAN_FFT_SEABED_SOURCE_DIR "${PROJECT_SOURCE_DIR}/assets/textures/WetSand")
set(OCEAN_FFT_SEABED_DIR "${CMAKE_CURRENT_BINARY_DIR}/seabed")
set(OCEAN_FFT_SEABED_FILES
    "${OCEAN_FFT_SEABED_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_Albedo.ktx"
    "${OCEAN_FFT_SEABED_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_Ord.ktx"
    "${OCEAN_FFT_SEABED_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_Normal.ktx"
    "${OCEAN_FFT_SEABED_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_Material.json"
    CACHE INTERNAL "Packed seabed texture files")
add_custom_command(
    OUTPUT ${OCEAN_FFT_SEABED_FILES}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${OCEAN_FFT_SEABED_DIR}"
    COMMAND "${OCEAN_FFT_TEXTURE_PYTHON}" "${OCEAN_FFT_SCRIPT_DIR}/texture_pack.py"
        --mode ord "${OCEAN_FFT_SEABED_SOURCE_DIR}" "${OCEAN_FFT_SEABED_MATERIAL_NAME}" "${OCEAN_FFT_SEABED_DIR}" 2048
    DEPENDS "${OCEAN_FFT_SCRIPT_DIR}/texture_pack.py"
        "${OCEAN_FFT_SEABED_SOURCE_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_4K-PNG_Color.png"
        "${OCEAN_FFT_SEABED_SOURCE_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_4K-PNG_AmbientOcclusion.png"
        "${OCEAN_FFT_SEABED_SOURCE_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_4K-PNG_Roughness.png"
        "${OCEAN_FFT_SEABED_SOURCE_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_4K-PNG_Displacement.png"
        "${OCEAN_FFT_SEABED_SOURCE_DIR}/${OCEAN_FFT_SEABED_MATERIAL_NAME}_4K-PNG_NormalGL.png"
    COMMENT "Packing the ${OCEAN_FFT_SEABED_MATERIAL_NAME} seabed textures"
    VERBATIM)
add_custom_target(ocean_fft_seabed_textures DEPENDS ${OCEAN_FFT_SEABED_FILES})
set_target_properties(ocean_fft_seabed_textures PROPERTIES FOLDER "Modules")

set(OCEAN_SHADER_MODULES
    "${OCEAN_FFT_SHADER_DIR}/OceanFft.slang"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/OceanRender.slang"
    "${PROJECT_SOURCE_DIR}/assets/shaders/compute/Quadtree/Quadtree.slang"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/SeaStateMask.slang")

set(OCEAN_SHADER_INCLUDE_DIRS
    "${OCEAN_FFT_GENERATED_SHADER_DIR}"
    "${PROJECT_SOURCE_DIR}/assets/shaders/common/Lighting"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean"
    "${PROJECT_SOURCE_DIR}/assets/shaders/common"
    "${NOISE_SHADER_DIR}")

lodestone_add_shader_cook(ocean_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME Ocean
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    POLICY_FILE "${OCEAN_FFT_SHADER_DIR}/OceanFftPolicy.toml"
    INCLUDE_DIRS ${OCEAN_SHADER_INCLUDE_DIRS}
    OPTIONS --O3 --g3
    MODULES ${OCEAN_SHADER_MODULES})
add_dependencies(ocean_shaders ocean_fft_support_data)
set_target_properties(ocean_shaders PROPERTIES FOLDER "Modules")

diamond_dogs_register_shader_modules(
    MODULES ${OCEAN_SHADER_MODULES}
    POLICY_FILES "${OCEAN_FFT_SHADER_DIR}/OceanFftPolicy.toml"
    INCLUDE_DIRS ${OCEAN_SHADER_INCLUDE_DIRS}
    DEPENDS ocean_fft_support_data)

# The water layer (OceanDeferred: specular AA and the water lighting) has a cook of its own, with no options and no
# policy file. In the ocean_shaders cook, a Lodestone worker sometimes fails to load the IR of HillaireAtmosphere,
# which OceanDeferred imports ("a worker cannot load the module", ModuleLoadFailed), depending on the load order.
set(OCEAN_WATER_SHADER_MODULE "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean/deferred/OceanDeferred.slang")
set(OCEAN_WATER_SHADER_INCLUDE_DIRS
    "${PROJECT_SOURCE_DIR}/assets/shaders/common/Lighting"
    "${PROJECT_SOURCE_DIR}/assets/shaders/shading/ocean"
    "${PROJECT_SOURCE_DIR}/assets/shaders/common"
    ${COLOR_PIPE_COMPOSITE_INCLUDE_DIRS})
lodestone_add_shader_cook(ocean_water_shaders
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cooked"
    OUTPUT_NAME OceanWater
    TARGETS spirv
    HOST_TYPES "math/ShaderHostTypes.hpp"
    INCLUDE_DIRS ${OCEAN_WATER_SHADER_INCLUDE_DIRS}
    MODULES "${OCEAN_WATER_SHADER_MODULE}")
add_dependencies(ocean_water_shaders color_pipe_shader_data)
set_target_properties(ocean_water_shaders PROPERTIES FOLDER "Modules")

diamond_dogs_register_shader_modules(
    MODULES "${OCEAN_WATER_SHADER_MODULE}"
    INCLUDE_DIRS ${OCEAN_WATER_SHADER_INCLUDE_DIRS}
    DEPENDS color_pipe_shader_data)

ADD_MODULE(ocean_simulation
    "simulation/OceanSimulation.cpp"
    "simulation/OceanSimulation.hpp"
    "simulation/SeaState.cpp"
    "simulation/SeaState.hpp"
    "simulation/SeaState.reflect.hpp"
    ${OCEAN_FFT_GENERATED_SOURCES})
target_include_directories(ocean_simulation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/simulation")
target_include_directories(ocean_simulation PRIVATE "${OCEAN_FFT_GENERATED_DIR}")
target_link_libraries(ocean_simulation PUBLIC gpu_pyramid rhi_resources rhi_system lodestone::client_library)
target_compile_definitions(ocean_simulation PUBLIC
    "NOMINMAX"
    "OCEAN_FFT_MANIFEST=\"$<TARGET_PROPERTY:ocean_shaders,LODESTONE_MANIFEST>\"")
add_dependencies(ocean_simulation ocean_shaders)

ADD_MODULE(ocean_foam
    "foam/FoamMaterial.cpp"
    "foam/FoamMaterial.hpp")
target_include_directories(ocean_foam PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/foam")
target_include_directories(ocean_foam PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(ocean_foam PUBLIC ocean_simulation PRIVATE gli)

# The GPU-free half of the ocean subsystem: settings, frame data builders, foam stepper, and clock.
ADD_MODULE(ocean_loom_frame
    "include/FoamStepper.hpp"
    "include/OceanClock.hpp"
    "include/OceanFrameData.hpp"
    "include/OceanSettings.hpp"
    "include/OceanSettings.reflect.hpp"
    "include/OceanTypes.hpp"
    "src/FoamStepper.cpp"
    "src/OceanClock.cpp"
    "src/OceanFrameData.cpp"
    "src/OceanTypes.cpp")
target_include_directories(ocean_loom_frame PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked")
target_link_libraries(ocean_loom_frame PUBLIC atmosphere_loom ocean_simulation lodestone::client_library)
add_dependencies(ocean_loom_frame ocean_shaders)

# The Loom subgraph builders for ocean simulation, sea-state mask, CDLOD quadtree, and surface rendering.
ADD_MODULE(ocean_loom
    "include/CdlodLoom.hpp"
    "include/OceanSimulationLoom.hpp"
    "include/SeaStateMaskLoom.hpp"
    "include/SurfaceLoom.hpp"
    "include/WaterLoom.hpp"
    "src/CdlodLoom.cpp"
    "src/OceanSimulationLoom.cpp"
    "src/SeaStateMaskLoom.cpp"
    "src/SurfaceLoom.cpp"
    "src/WaterLoom.cpp")
target_include_directories(ocean_loom PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/cooked")
target_link_libraries(ocean_loom PUBLIC ocean_loom_frame gpu_pyramid_loom loom_vulkan lodestone::client_library)
add_dependencies(ocean_loom ocean_shaders ocean_water_shaders)
