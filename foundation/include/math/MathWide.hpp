#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
#include "math/Batch.hpp"

// The older names of the batches of eight. New code uses Batch and names its count.
namespace math
{

using FloatVector8 = Batch<float, 8>;
using IntVector8 = Batch<int32_t, 8>;
using VectorMask8 = BatchMask<8>;
using Float32x8 = StoredBatch<float, 8>;
using Int32x8 = StoredBatch<int32_t, 8>;
using FloatVector8x2 = Interleaved2<8>;
using FloatVector8x4 = Interleaved4<8>;

[[nodiscard]] DD_MATH_FORCEINLINE FloatVector8x2 LoadInterleaved2(const float* ptr) noexcept
{
    return LoadInterleaved2<8>(ptr);
}

[[nodiscard]] DD_MATH_FORCEINLINE FloatVector8x4 LoadInterleaved4(const float* ptr) noexcept
{
    return LoadInterleaved4<8>(ptr);
}

}

#endif // !DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
