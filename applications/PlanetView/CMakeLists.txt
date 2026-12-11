# PlanetView: the planet viewer. Planet data goes in (PlanetGen captures today), render output comes out. README.md
# explains the parts; docs/planetgen-terrain-plan.md has the plan. Infrastructure only for now: no GPU.
add_library(planet_view_core STATIC
    "src/CaptureImport.cpp"
    "src/CaptureImport.hpp"
    "src/ViewOptions.cpp"
    "src/ViewOptions.hpp")
target_include_directories(planet_view_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(planet_view_core PRIVATE "${PROJECT_SOURCE_DIR}/third_party/json/include")
target_link_libraries(planet_view_core PUBLIC planet_geo)
target_compile_definitions(planet_view_core PRIVATE "NOMINMAX")
set_target_properties(planet_view_core PROPERTIES FOLDER "Applications/PlanetView" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)

add_executable(PlanetView "src/main.cpp")
target_link_libraries(PlanetView PRIVATE planet_view_core)
target_compile_definitions(PlanetView PRIVATE "NOMINMAX")
set_target_properties(PlanetView PROPERTIES FOLDER "Applications/PlanetView" CXX_STANDARD 23 CXX_STANDARD_REQUIRED YES)
