#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BITS_HPP
    // so that clangd can parse this file by itself
    #include "math/MathBits.hpp"
#endif

namespace math
{

DD_MATH_FORCEINLINE uint64_t SpreadBits(uint32_t value) noexcept
{
#if DD_MATH_BITS_BACKEND_BMI2
    return _pdep_u64(value, 0x5555555555555555ull);
#else
    uint64_t bits = value;
    bits = (bits | (bits << 16u)) & 0x0000FFFF0000FFFFull;
    bits = (bits | (bits << 8u)) & 0x00FF00FF00FF00FFull;
    bits = (bits | (bits << 4u)) & 0x0F0F0F0F0F0F0F0Full;
    bits = (bits | (bits << 2u)) & 0x3333333333333333ull;
    bits = (bits | (bits << 1u)) & 0x5555555555555555ull;
    return bits;
#endif
}

DD_MATH_FORCEINLINE uint32_t CompactBits(uint64_t value) noexcept
{
#if DD_MATH_BITS_BACKEND_BMI2
    return static_cast<uint32_t>(_pext_u64(value, 0x5555555555555555ull));
#else
    value &= 0x5555555555555555ull;
    value = (value | (value >> 1u)) & 0x3333333333333333ull;
    value = (value | (value >> 2u)) & 0x0F0F0F0F0F0F0F0Full;
    value = (value | (value >> 4u)) & 0x00FF00FF00FF00FFull;
    value = (value | (value >> 8u)) & 0x0000FFFF0000FFFFull;
    value = (value | (value >> 16u)) & 0x00000000FFFFFFFFull;
    return static_cast<uint32_t>(value);
#endif
}

}
