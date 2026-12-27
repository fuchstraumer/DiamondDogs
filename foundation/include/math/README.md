# DiamondDogs Math Library: Architecture & Rules

This library enforces a strict separation between **Storage Types** and **SIMD Execution Types**. To avoid performance footguns and compiler errors, strictly adhere to the following rules when interacting with this API.

## 1. Storage vs. SIMD Types (The Golden Rule)
`MathStorage.hpp` has the storage types with no SIMD backend. Include it in code, such as generated shader host headers, that only stores and sends data.

*   **Storage Types:** `Float2`, `Float3`, `Float4`, `Float3x3`, `Float4x3`, `Float4x4`.
*   **SIMD Types:** `Vector`, `Matrix`, `Quaternion`, `VectorMask`.

**INVARIANT:** **NEVER** store `Vector`, `Matrix`, or `Quaternion` inside classes, structs, or standard containers. They are 16-byte aligned hardware registers meant exclusively for transient, hot-loop math. Always persist data using Storage Types.

## 2. Row and Column Accessors
`Row()` and `Column()` on the storage matrices return a storage type by value. No proxy objects exist, so `auto` is safe there.

| Matrix | `Row(i)` | `Column(i)` |
|---|---|---|
| `Float3x3` | `Float3` | `Float3` |
| `Float4x3` | `Float3` | `Float4` |
| `Float4x4` | `Float4` | `Float4` |

To get a `Vector`, convert the result with `ToVector(m.Row(0))`, or call `RowVector(m, 0)` and `ColumnVector(m, 0)`. A `Float3` row or column becomes a `Vector` with `w = 0`.

**INVARIANT:** `FromVector()` still returns a proxy (`detail::FromVectorProxy`). **NEVER** use `auto` with it. Name the target type.

```cpp
// WRONG: Captures a FromVectorProxy
auto myPos = FromVector(simdVec);

// RIGHT: Name the target type
Float3 myPos = FromVector(simdVec);
Float4 myRow = mat.Row(0);
Vector myRowVec = RowVector(mat, 0);
```

## 3. When to use SIMD (The Rule of Three)
Do not eagerly convert to `Vector`/`Matrix` for everything. Moving data between standard memory (GPRs) and SIMD registers has a cost.

*   **Stay in Storage Types (`Float3`) if:** You are doing 1-2 simple operations (e.g., a single addition `pos += vel * dt`, or a single `Dot()` for a branch).
*   **Move to SIMD (`Vector`) if:** You are doing **3 or more** chained operations (e.g., Normalize, Cross, and Dot).
*   **ALWAYS use SIMD for:** 
    *   Matrix math. Matrix multiplication throughput is vastly superior in SIMD.
    *   Transcendental math. `Vector::SinCos()`, `Exp2()`, and `Log2()` process 4 lanes simultaneously using optimized polynomials.

## 4. Platform-Specific Heuristics: WASM vs. x86_64
*   **x86_64 (Desktop):** The CPU hides transition latencies well. The Rule of Three is forgiving.
*   **WASM (Web):** Memory-to-SIMD transitions are expensive. **Batch data, not operations.** Load a `Matrix` into SIMD *once*, then loop over contiguous arrays of `Float3` to transform them in-place. Minimize crossing the boundary.

## 5. Homogeneous/Affine Math Assumptions
The free `operator*` overloads for Storage Types make specific affine assumptions to save cycles:
*   `Float4x3 * Float4`: Assumes an implicit `(0,0,0,1)` 4th column. Passes `w` through unchanged.
*   `Float4x4 * Float3`: Drops the `w` component from the output. **No perspective divide is performed.**

If you need true perspective-correct homogeneous math (like `TransformCoord`), move to SIMD and use `Transform<3>()`.

## 6. Conversion Cheat Sheet

**To SIMD (Start of Math):**
```cpp
Vector v = ToVector(f3);
Matrix m = ToMatrix(f4x4);
Vector row = RowVector(f4x4, 0);       // same as ToVector(f4x4.Row(0))
Vector column = ColumnVector(f4x4, 0); // same as ToVector(f4x4.Column(0))
```

**To Storage (End of Math):**
```cpp
Float3 f3 = FromVector(v);
Float4x4 f4x4 = FromMatrix<Float4x4>(m); // Explicit template required for Matrix return
```

**Constants:**
*   Storage: `Float3x3::Identity()`, `Float4x4::Zero()`
*   SIMD: `Vector::Identity()` `(1,1,1,1)`, `Vector::Zero()`, `Matrix::Identity()`
*   SIMD directions: `Vector::Up()`, `Vector::Forward()`, etc
    * World Space is strictly Right-Handed (+X Right, +Y Up, -Z Forward). Do not invert Z when adapting academic equations.
    * Exercise caution when referencing D3D or LH-coordinate-system maths, as conversion will be needed there.

## 7. Double precision

`MathDouble.hpp` has `Double3`, a storage type with scalar operations (`+`, `-`, scale, `Dot`, `Cross`,
`Length`, `Normalized`, `ToFloat3`). It has no SIMD backend.

*   **Use it for** positions at planet or solar-system scale. float has a 24-bit mantissa: one float step at Earth
    radius (6.4e6 m) is about 0.5 m, and at 1 AU it is about 10 km.
*   **Leave double early.** Subtract two `Double3` positions (for example a point minus the camera), then convert the
    small result with `ToFloat3()` and continue with `Vector` and `Matrix`.
*   **Hot loops:** if a loop over many `Double3` values is hot, write a file-local AVX2 (`__m256d`) kernel in the
    `.cpp`. The maintainer moves proven kernels into this library, with a scalar WASM fallback.

## 8. Batches

`Batch.hpp` has `Batch<T, N>`: N items of T side by side, one lane per item, for loops over long arrays. T is `float` or `int32_t`.
`BatchDouble.hpp` adds `Batch<double, 4>`. Use `Vector` or `DoubleVector` for one 3D or 4D value.

**N is a count of items, not a register size.** The backend decides how many registers that takes:

| | AVX2 | WASM SIMD128 |
|---|---|---|
| `Batch<float, 8>`, `Batch<int32_t, 8>` | one register | two |
| `Batch<float, 4>`, `Batch<int32_t, 4>` | one, of 128 bits | one |
| `Batch<double, 4>` | one | two |
| 16 lanes and more | two and more | four and more |

*   **Name the count once per loop**, and write no other 4 or 8: `constexpr int32_t k_Lanes = math::k_FloatLanes;`. A loop that has
    doubles in it uses `k_DoubleLanes` for all its types.
*   **A float sum keeps a fixed count**, for example `Batch<float, 8>`. The bits of a sum depend on the count, so a count that follows
    the machine changes the result from machine to machine.
*   **One `BatchMask<N>` serves all types** of a loop: a compare of floats can select doubles.
*   **`MultiplyAdd` rounds once on the desktop and twice on WASM** (`k_FusesMultiplyAdd`), so the last bits can differ there.
*   **`Min` and `Max` of a batch** give the same lane as `std::min` and `std::max` on a tie, signed zeros included. Those of
    `DoubleVector` give the other operand.
*   `Batch::Ramp(first)` is first, first + 1, and so on.
*   **Do not load data that overlaps a store of a moment ago.** A load that is only partly inside a fresh store cannot take the
    data from the store buffer, and it stalls. An in-place sweep over a row does this. Hold the store back by one group.
*   **The last group** of a row can overlap the one before it, when the result of a cell does not depend on being done twice.
*   Gathers help when the scalar loop mispredicts its branches. They do not help a loop that waits for memory. WASM has no gather: it is
    one load per lane.
*   `StoredBatch<T, N>` is the form that you can keep in memory.

`FloatVector8`, `IntVector8`, `VectorMask8` (`MathWide.hpp`), `IntVector4` and `VectorMaskD` (`MathDouble.hpp`) are older names of these
types. New code uses `Batch`.

The backends are AVX2, WASM SIMD128 and plain loops (`DD_MATH_BATCH_FORCE_SCALAR`, for all types above and for `MathDouble.hpp`).
`Batch.hpp` declares each function once. A backend file defines it for the counts that fit a register, and `BatchHalves.inl` makes the larger
counts from two halves. `BatchTests.cpp` tests every count on every backend.

Note that all matrix types are default-initialized (when not given constructor arguments) as identity matrices.
