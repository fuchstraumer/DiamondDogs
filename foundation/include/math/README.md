# DiamondDogs Math Library: Architecture & Rules

This library separates **Storage Types** from **SIMD Execution Types**. Follow these rules to avoid performance stalls and compiler errors.

## 1. Storage vs. SIMD Types

`MathStorage.hpp` defines the storage types without any SIMD backend. Include it in headers (such as generated shader host headers) that only store or transmit data.

- **Storage types:** `Float2`, `Float3`, `Float4`, `Float3x3`, `Float4x3`, `Float4x4`.
- **SIMD types:** `Vector`, `Matrix`, `Quaternion`, `VectorMask`.

**Invariant:** Never store `Vector`, `Matrix`, or `Quaternion` in classes, structs, or standard containers. They are 16-byte aligned register types for transient hot-loop math. Persist data with storage types.

All matrix types default-initialize to the identity matrix.

## 2. Row and Column Accessors

`Row()` and `Column()` on storage matrices return a storage type by value (`auto` is safe):

| Matrix | `Row(i)` | `Column(i)` |
|---|---|---|
| `Float3x3` | `Float3` | `Float3` |
| `Float4x3` | `Float3` | `Float4` |
| `Float4x4` | `Float4` | `Float4` |

Convert to `Vector` with `ToVector(m.Row(0))`, or call `RowVector(m, 0)` and `ColumnVector(m, 0)`. A `Float3` row or column becomes a `Vector` with `w = 0`.

**Invariant:** `FromVector()` returns a proxy (`detail::FromVectorProxy`). Never use `auto` with it; declare the target type explicitly:

```cpp
// WRONG: captures FromVectorProxy
auto myPos = FromVector(simdVec);

// RIGHT: explicit target type
Float3 myPos = FromVector(simdVec);
Float4 myRow = mat.Row(0);
Vector myRowVec = RowVector(mat, 0);
```

## 3. When to Use SIMD

Moving values between scalar registers and SIMD registers has a cost.

- **Stay in storage types (`Float3`)** for 1–2 simple operations (for example, `pos += vel * dt` or a single `Dot()` for a branch).
- **Move to SIMD (`Vector`)** for **3 or more** chained operations (for example, normalize, cross, and dot).
- **Always use SIMD** for matrix math and transcendentals (`Vector::SinCos()`, `Exp2()`, `Log2()` compute 4 lanes at once).

## 4. Platform Notes: x86_64 vs. WASM

- **x86_64:** Out-of-order execution hides transition latency well.
- **WASM:** Memory-to-SIMD transitions are expensive. Load a `Matrix` into SIMD once, then loop over contiguous arrays of `Float3` in place.

## 5. Affine Assumptions on Storage Operators

Free `operator*` overloads for storage types assume affine transforms:

- `Float4x3 * Float4` assumes an implicit `(0, 0, 0, 1)` fourth column and passes `w` through unchanged.
- `Float4x4 * Float3` drops `w` and performs no perspective divide.

For perspective-correct homogeneous transforms (such as `TransformCoord`), convert to SIMD and call `Transform<3>()`.

## 6. Conversion Cheat Sheet

To SIMD:

```cpp
Vector v = ToVector(f3);
Matrix m = ToMatrix(f4x4);
Vector row = RowVector(f4x4, 0);       // same as ToVector(f4x4.Row(0))
Vector column = ColumnVector(f4x4, 0); // same as ToVector(f4x4.Column(0))
```

To storage:

```cpp
Float3 f3 = FromVector(v);
Float4x4 f4x4 = FromMatrix<Float4x4>(m); // explicit template argument required
```

Constants and coordinates:

- Storage: `Float3x3::Identity()`, `Float4x4::Zero()`.
- SIMD: `Vector::Identity()` `(1, 1, 1, 1)`, `Vector::Zero()`, `Matrix::Identity()`.
- Directions: `Vector::Up()`, `Vector::Forward()`, and siblings.
- World space is right-handed (`+X` right, `+Y` up, `-Z` forward). Do not invert Z when adapting academic equations; convert carefully when referencing D3D or left-handed sources.

## 7. Double Precision

`MathDouble.hpp` provides `Double2`, `Double3`, `Double4`, `Double3x3`, `Double4x4`, and SIMD types (`DoubleVector`, `DoubleMatrix`, `DoubleVector3x4`, `DoubleFrustumSoA`).

- Use double precision for planet-scale or solar-system-scale positions. A `float` step at Earth radius (6.4e6 m) is about 0.5 m; at 1 AU it is about 10 km.
- Leave double early: subtract two `Double3` positions (such as a point minus the camera), convert the small delta with `ToFloat3()`, and continue in float SIMD.
- Use `DoubleVector`, `DoubleMatrix`, and `DoubleVector3x4` for hot double-precision loops rather than writing raw intrinsics outside `foundation/include/math/`.

## 8. Batches

`Batch.hpp` defines `Batch<T, N>` (for `float` and `int32_t`) and `BatchDouble.hpp` adds `Batch<double, 4>`. A batch stores `N` independent items side by side for array loops. Use `Vector` or `DoubleVector` for a single 3D/4D value.

`N` is a lane count, not a register width:

| Type | AVX2 | WASM SIMD128 |
|---|---|---|
| `Batch<float, 8>`, `Batch<int32_t, 8>` | 1 register | 2 registers |
| `Batch<float, 4>`, `Batch<int32_t, 4>` | 1 × 128-bit register | 1 register |
| `Batch<double, 4>` | 1 register | 2 registers |
| 16+ lanes | 2+ registers | 4+ registers |

Rules:

- Declare the lane count once per loop (`constexpr int32_t k_Lanes = math::k_FloatLanes;`). Use `k_DoubleLanes` for all types in a loop that mixes doubles.
- Keep a fixed lane count (such as `Batch<float, 8>`) for float reductions whose bits must match across machines.
- One `BatchMask<N>` works across all types with the same `N`.
- `MultiplyAdd` fuses to one rounding on desktop and two on WASM (`k_FusesMultiplyAdd`).
- `Batch::Min` and `Batch::Max` match `std::min` / `std::max` on ties (including signed zeros); `DoubleVector::Min` / `Max` return the other operand.
- `Batch::Ramp(first)` produces `first, first + 1, ...`.
- Avoid loading data that partially overlaps a recent store (store-to-load forwarding stall). In in-place row sweeps, delay the store by one batch.
- The final batch of a row may overlap the previous batch when idempotent writes are safe.
- Gathers help when scalar branches mispredict, not when the loop is memory-bound. WASM lowers gather to scalar lane loads.
- Do not gather with a constant stride of 2 or 4: use `LoadInterleaved2` or `LoadInterleaved4` (floats, and ints for 4). Four neighbor indices per cell on a Ryzen 7800X3D, per cell: 0.15 ns interleaved, 0.44 ns scalar, 0.96 ns gather.
- Use `StoredBatch<T, N>` to store batch values in memory.

Older aliases (`FloatVector8`, `IntVector8`, `VectorMask8` in `MathWide.hpp`, and `IntVector4`, `VectorMaskD` in `MathDouble.hpp`) remain for compatibility. New code uses `Batch`.

Backends are AVX2, WASM SIMD128, and scalar (`DD_MATH_BATCH_FORCE_SCALAR`). `BatchHalves.inl` composes wider counts from two halves. `BatchTests.cpp` tests every count on every backend.
