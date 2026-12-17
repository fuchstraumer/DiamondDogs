ADD_MODULE(ocean_camera
    "include/ArcballCamera.hpp"
    "include/ArcballController.hpp"
    "src/ArcballCamera.cpp"
    "src/ArcballController.cpp")

target_include_directories(ocean_camera PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/foundation/include")
