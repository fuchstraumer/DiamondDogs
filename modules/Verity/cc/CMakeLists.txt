set(VERITY_CC_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/AssetCookRules.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/BasisChannelPack.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/BasisEncodeKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/CanonicalMesh.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/FbxMeshExtractKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/Ktx2Transcoder.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/Ktx2ValidateKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/MegapackMeshKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/MeshCookKinds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/MeshPackKind.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/RuntimeMesh.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/cook/SnapshotCook.hpp"
)

set(VERITY_CC_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetCookRules.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/BasisChannelPack.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/BasisEncodeKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CanonicalMesh.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/FbxMeshExtractKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Ktx2Transcoder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Ktx2ValidateKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MegapackMeshKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MeshCookKinds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/MeshPackKind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/RuntimeMesh.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/SnapshotCook.cpp"
)

if(NOT TARGET ufbx_lib)
    add_library(ufbx_lib STATIC
        "${PROJECT_SOURCE_DIR}/third_party/ufbx/ufbx.c"
    )
    target_include_directories(ufbx_lib PUBLIC
        "${PROJECT_SOURCE_DIR}/third_party/ufbx"
    )
    set_target_properties(ufbx_lib PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        FOLDER "ThirdParty"
    )
    if(MSVC)
        target_compile_options(ufbx_lib PRIVATE /W0)
    else()
        target_compile_options(ufbx_lib PRIVATE -w)
    endif()
endif()

if(NOT TARGET meshoptimizer)
    set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/meshoptimizer"
                     "${CMAKE_BINARY_DIR}/third_party/meshoptimizer"
                     EXCLUDE_FROM_ALL)
    set_target_properties(meshoptimizer PROPERTIES FOLDER "ThirdParty")
endif()

if(NOT TARGET basisu_transcoder)
    add_library(basisu_transcoder STATIC
        "${PROJECT_SOURCE_DIR}/third_party/basis_universal/transcoder/basisu_transcoder.cpp"
        "${PROJECT_SOURCE_DIR}/third_party/basis_universal/zstd/zstd.c"
    )
    target_include_directories(basisu_transcoder PUBLIC
        "${PROJECT_SOURCE_DIR}/third_party/basis_universal"
    )
    target_compile_definitions(basisu_transcoder PUBLIC
        BASISD_SUPPORT_KTX2=1
        BASISD_SUPPORT_KTX2_ZSTD=1
        BASISD_SUPPORT_BC7=1
        BASISD_SUPPORT_ATC=0
        BASISD_SUPPORT_PVRTC1=0
        BASISD_SUPPORT_PVRTC2=0
        BASISD_SUPPORT_FXT1=0
        BASISD_SUPPORT_ETC2_EAC_A8=0
    )
    set_target_properties(basisu_transcoder PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED YES
        FOLDER "ThirdParty"
    )
    if(MSVC)
        target_compile_options(basisu_transcoder PRIVATE /W0)
    else()
        target_compile_options(basisu_transcoder PRIVATE -w)
    endif()
endif()

add_module(verity_cc
    ${VERITY_CC_HEADERS}
    ${VERITY_CC_SOURCES}
)

target_include_directories(verity_cc PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../types/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../Assets/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../ContentCompiler/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

target_include_directories(verity_cc PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/json/include"
)

target_link_libraries(verity_cc PUBLIC
    verity
    asset_types
    content_compiler
    foundation
)

target_link_libraries(verity_cc PRIVATE
    meshoptimizer
    basisu_transcoder
)

set_target_properties(verity_cc PROPERTIES FOLDER "Modules")

if(COMMAND bootstrap_assert_no_rhi)
    bootstrap_assert_no_rhi(verity_cc)
endif()

if(NOT TARGET basisu_encoder)
    set(BASISU_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/basis_universal"
                     "${CMAKE_BINARY_DIR}/third_party/basis_universal"
                     EXCLUDE_FROM_ALL)

    # basis writes basisu.exe of each known configuration to one folder of its checkout. With CMAKE_CROSS_CONFIGS=all
    # those are several rules for one file, and ninja refuses the Profile build.
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" configUpper)
        set_target_properties(basisu PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${configUpper} "${CMAKE_BINARY_DIR}/third_party/basis_universal/bin/${config}")
    endforeach()

    if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(basisu_encoder PRIVATE -clang:-msse4.1)
    endif()
endif()

add_executable(VerityBasisEncoder
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/VerityBasisEncoder.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/BasisChannelPack.cpp"
)

target_link_libraries(VerityBasisEncoder PRIVATE
    basisu_encoder
)

target_include_directories(VerityBasisEncoder PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/third_party/basis_universal"
    "${PROJECT_SOURCE_DIR}/third_party/stb"
)

if(MSVC)
    target_compile_definitions(VerityBasisEncoder PRIVATE NOMINMAX)
    target_compile_options(VerityBasisEncoder PRIVATE /W4)
endif()

set_target_properties(VerityBasisEncoder PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
    FOLDER "Tools"
)

add_executable(VerityMeshImporter
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/VerityMeshImporter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CanonicalMesh.cpp"
)

target_link_libraries(VerityMeshImporter PRIVATE
    ufbx_lib
    foundation
)

target_include_directories(VerityMeshImporter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include"
)

if(MSVC)
    target_compile_definitions(VerityMeshImporter PRIVATE NOMINMAX)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(VerityMeshImporter PRIVATE /W4 -Wno-missing-field-initializers)
    else()
        target_compile_options(VerityMeshImporter PRIVATE /W4)
    endif()
endif()

set_target_properties(VerityMeshImporter PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES
    FOLDER "Tools"
)
