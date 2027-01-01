# Verity CLI (vy): offline asset tool with zero RHI dependencies.
add_executable(VerityCli "main.cpp")
target_link_libraries(VerityCli PRIVATE verity_tools agent_tools verity_assets verity foundation)
target_include_directories(VerityCli PRIVATE
    "${PROJECT_SOURCE_DIR}/foundation/include"
    "${PROJECT_SOURCE_DIR}/third_party/json/include")
set_target_properties(VerityCli PROPERTIES
    OUTPUT_NAME "vy"
    FOLDER "Applications"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED YES)

if(MSVC)
    target_compile_definitions(VerityCli PRIVATE "NOMINMAX")
endif()

bootstrap_assert_no_rhi(VerityCli)
