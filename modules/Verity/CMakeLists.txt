set(VERITY_TYPES_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/types/include/verity/VerityIds.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/types/include/verity/VerityRefs.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/types/include/verity/AssetHeader.hpp"
)

set(VERITY_TYPES_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/types/src/VerityIds.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/types/src/AssetHeader.cpp"
)

add_library(verity_types STATIC
    ${VERITY_TYPES_HEADERS}
    ${VERITY_TYPES_SOURCES}
)

target_include_directories(verity_types PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/types/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include"
)

target_link_libraries(verity_types PUBLIC foundation)

if(DIAMOND_DOGS_COMPILER_IS_CL)
    target_compile_options(verity_types PRIVATE $<$<CONFIG:RELEASE>:/MP> $<$<CONFIG:RELWITHDEBINFO>:/MP>)
endif()

if(MSVC)
    target_compile_options(verity_types PRIVATE $<$<CONFIG:RELEASE>:/Oi> $<$<CONFIG:RELWITHDEBINFO>:/Oi>)
    target_compile_definitions(verity_types PRIVATE "NOMINMAX")
    target_compile_options(verity_types PRIVATE "/arch:AVX2")
endif()

set_target_properties(verity_types PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
set_target_properties(verity_types PROPERTIES FOLDER "Modules")
diamond_dogs_add_pch(verity_types LIBRARY)

if(NOT EMSCRIPTEN)
    set(VERITY_HEADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/VerityResult.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/TypeRegistry.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/BlobStore.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/AssetFile.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/PrototypeFlatten.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/AssetValidator.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/AssetMerge.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/AssetPath.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/AssetIndex.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/Proposal.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/EpochReclaimer.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/Snapshot.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/ProposalApply.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/Committer.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/Proposer.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/HostLock.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/SessionJournal.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/FileWriter.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/FileWatcher.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/IndexWriter.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/verity/VerityHost.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetJson.hpp"
    )

    set(VERITY_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/VerityResult.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/TypeRegistry.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/BlobStore.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetFile.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/PrototypeFlatten.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetJson.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetValidator.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetMerge.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetPath.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/AssetIndex.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Proposal.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/EpochReclaimer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Snapshot.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ProposalApply.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Committer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/Proposer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/HostLock.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/SessionJournal.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/FileWriter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/FileWatcher.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/IndexWriter.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/VerityHost.cpp"
    )

    add_module(verity
        ${VERITY_HEADERS}
        ${VERITY_SOURCES}
    )

    target_include_directories(verity PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/types/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation/include"
    )

    target_include_directories(verity PRIVATE
        "${PROJECT_SOURCE_DIR}/third_party/json/include"
    )

    target_link_libraries(verity PUBLIC verity_types foundation)
    target_link_libraries(verity PRIVATE blake3 sqlite3)

    add_subdirectory(assets)
    add_subdirectory(cc)
    add_subdirectory(ui)
    add_subdirectory(tools)
endif()
