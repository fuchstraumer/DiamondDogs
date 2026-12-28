ADD_MODULE(ocean_camera
    "include/ArcballCamera.hpp"
    "include/ArcballController.hpp"
    "include/ArcballInputAdapter.hpp"
    "src/ArcballCamera.cpp"
    "src/ArcballController.cpp"
    "src/ArcballInputAdapter.cpp")

target_include_directories(ocean_camera PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include")

target_link_libraries(ocean_camera PUBLIC input_system)
