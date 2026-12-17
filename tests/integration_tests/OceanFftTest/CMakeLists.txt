# Runs the OceanFft compute chain headless through ocean_simulation (applications/OceanFft), and compares the IFFT
# kernels, the conjugate pass, and the tick-IFFT-resolve chain with double precision on the CPU.
ADD_INTEGRATION_TEST(OceanFftTest
    "main.cpp"
    "../fixtures/HeadlessBoot.hpp"
    "../fixtures/HeadlessBoot.cpp")
target_include_directories(OceanFftTest PRIVATE
    "${PROJECT_SOURCE_DIR}/modules/ColorPipe/include")
target_link_libraries(OceanFftTest PRIVATE ocean_simulation color_pipe bootstrap_vulkan)
add_test(NAME OceanFftTest COMMAND OceanFftTest)
