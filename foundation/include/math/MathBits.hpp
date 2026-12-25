#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BITS_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_BITS_HPP
#include "math/MathStorage.hpp"
#include <cstdint>

// Autodetects BMI2 (cl.exe defines no __BMI2__, so __AVX2__ stands in); DD_MATH_BITS_FORCE_SCALAR overrides
#if (defined(__BMI2__) || (defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__))) && \
    !defined(DD_MATH_BITS_FORCE_SCALAR)
    #define DD_MATH_BITS_BACKEND_BMI2 1
#else
    #define DD_MATH_BITS_BACKEND_BMI2 0
#endif

#if DD_MATH_BITS_BACKEND_BMI2
    #include <immintrin.h>
#endif

// Bit interleave for Morton codes and HEALPix nested indices.
namespace math
{

// Bit i of value goes to bit 2i of the result. The odd bits are 0.
[[nodiscard]] uint64_t SpreadBits(uint32_t value) noexcept;
// Collects the even bits: bit 2i of value goes to bit i of the result.
[[nodiscard]] uint32_t CompactBits(uint64_t value) noexcept;

}

#include "math/MathBits.inl"

#endif // !DIAMONDDOGS_FOUNDATION_MATH_BITS_HPP
