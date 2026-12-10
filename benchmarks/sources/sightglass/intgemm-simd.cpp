// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// sightglass-intgemm-simd: Sightglass's intgemm-simd benchmark (benchmarks/intgemm-simd/benchmark.cpp),
// adapted to run(iterations): intgemm's integer matrix multiplication, its SSSE3 8-bit and SSE2 16-bit
// kernels lowered to Wasm SIMD by Sightglass's wasm_sse_compat.h, with Sightglass's patch selecting them (no
// CPUID on Wasm). Sightglass times one Multiply of three shapes per kernel, the third sized by a file it
// reads through WASI, and prints the times; here the shapes are fixed, A and B are prepared at setup
// (run(0)), and every iteration multiplies each shape with both kernels and folds the outputs into the
// checksum. The matrices come from a xorshift generator instead of std::mt19937, which would pull in libc++'s
// distributions. intgemm is the commit scripts/tools.lock pins (intgemm.*), fetched and patched by
// benchmarks/build-guests.sh.
#include <stddef.h>
#include <stdint.h>

#include <intgemm/aligned.h>
#include <intgemm/callbacks.h>
#include <intgemm/intgemm.h>
#include <intgemm/sse2_gemm.h>
#include <intgemm/ssse3_gemm.h>

namespace
{

/// The checksum's FNV-1a steps over bytes, as benchmarks/shim/benchmark.h's benchmark_mix_bytes() takes them.
/// That header is not included: its ctype functions clash with libc++'s, which intgemm includes.
uint64_t mixBytes(uint64_t checksum, void const* bytes, size_t size)
{
    auto const* const begin = static_cast<unsigned char const*>(bytes);
    for (auto const* byte = begin; byte != begin + size; ++byte)
        checksum = (checksum ^ *byte) * UINT64_C(0x100000001b3);
    return checksum;
}

/// The checksum every guest starts from: FNV-1a's offset basis (BENCHMARK_CHECKSUM_SEED).
constexpr auto kChecksumSeed = UINT64_C(0xcbf29ce484222325);

/// A matrix product's shape: A is rows × width, B is width × columns. intgemm wants width a multiple of 64
/// and columns a multiple of 8.
struct Shape
{
    intgemm::Index rows;
    intgemm::Index width;
    intgemm::Index columns;
};

/// Sightglass's first two shapes, and its third (the sized one) at 32 rows.
constexpr Shape kShapes[] = { { 1, 64, 8 }, { 8, 256, 256 }, { 32, 256, 256 } };
constexpr auto kShapeCount = sizeof kShapes / sizeof kShapes[0];

/// The quantization multipliers Sightglass's benchmark uses: values in [-1, 1) to 127 / 2.
constexpr auto kQuantMultiplier = 127.0f / 2.0f;
constexpr auto kUnquantMultiplier = 1.0f / (kQuantMultiplier * kQuantMultiplier);

/// Floats in [-1, 1) from a xorshift32 generator.
class Random
{
  public:
    explicit Random(uint32_t seed): _state { seed } {}
    float next()
    {
        _state ^= _state << 13;
        _state ^= _state >> 17;
        _state ^= _state << 5;
        return static_cast<float>(static_cast<int32_t>(_state)) / 2147483648.0f;
    }

  private:
    uint32_t _state;
};

/// One shape's matrices, prepared for one kernel, and its output.
template <class Backend>
struct Prepared
{
    using Integer = typename Backend::Integer;

    Prepared(Shape shape, Random& random):
        shape { shape },
        a(shape.rows * shape.width),
        b(shape.width * shape.columns),
        output(shape.rows * shape.columns)
    {
        intgemm::AlignedVector<float> floatA(shape.rows * shape.width);
        intgemm::AlignedVector<float> floatB(shape.width * shape.columns);
        for (auto& value: floatA)
            value = random.next();
        for (auto& value: floatB)
            value = random.next();
        Backend::PrepareA(floatA.begin(), a.begin(), kQuantMultiplier, shape.rows, shape.width);
        Backend::PrepareB(floatB.begin(), b.begin(), kQuantMultiplier, shape.width, shape.columns);
    }

    /// Multiplies, and folds the output's bits into @p checksum.
    uint64_t multiply(uint64_t checksum)
    {
        Backend::Multiply(a.begin(),
                          b.begin(),
                          shape.rows,
                          shape.width,
                          shape.columns,
                          intgemm::callbacks::UnquantizeAndWrite(kUnquantMultiplier, output.begin()));
        return mixBytes(checksum, output.begin(), output.size() * sizeof(float));
    }

    Shape shape;
    intgemm::AlignedVector<Integer> a;
    intgemm::AlignedVector<Integer> b;
    intgemm::AlignedVector<float> output;
};

} // namespace

extern "C" __attribute__((export_name("run"))) int64_t run(int32_t iterations)
{
    auto random = Random { 0x9e3779b9U };
    // Each shape for each kernel: an array of uninitialized storage would need placement new, so the shapes
    // are spelled out.
    Prepared<intgemm::SSSE3::Kernels8> eightBit[kShapeCount] = { { kShapes[0], random },
                                                                 { kShapes[1], random },
                                                                 { kShapes[2], random } };
    Prepared<intgemm::SSE2::Kernels16> sixteenBit[kShapeCount] = { { kShapes[0], random },
                                                                   { kShapes[1], random },
                                                                   { kShapes[2], random } };
    auto checksum = kChecksumSeed;
    for (auto iteration = int32_t { 0 }; iteration < iterations; ++iteration)
    {
        for (auto& prepared: eightBit)
            checksum = prepared.multiply(checksum);
        for (auto& prepared: sixteenBit)
            checksum = prepared.multiply(checksum);
    }
    return static_cast<int64_t>(checksum);
}
