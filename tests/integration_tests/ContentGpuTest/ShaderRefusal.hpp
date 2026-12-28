#pragma once
#ifndef DIAMOND_DOGS_CONTENT_GPU_TEST_SHADER_REFUSAL_HPP
#define DIAMOND_DOGS_CONTENT_GPU_TEST_SHADER_REFUSAL_HPP

// While one lives, the driver seems to refuse each ScaleBiasCS shader, as if it were out of memory. This test program
// has its own vkGetDeviceProcAddr for that, which rhi_system then links to.
class ShaderRefusal
{
public:
    ShaderRefusal() noexcept;
    ~ShaderRefusal();
    ShaderRefusal(const ShaderRefusal&) = delete;
    ShaderRefusal& operator=(const ShaderRefusal&) = delete;
};

#endif // !DIAMOND_DOGS_CONTENT_GPU_TEST_SHADER_REFUSAL_HPP
