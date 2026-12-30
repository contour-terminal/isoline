// SPDX-License-Identifier: Apache-2.0
// x86-64's AVX-512 fusion rows (P5b Task 23c, Decision D23): a bitwise tree of at most three leaves is one
// vpternlogd whose immediate is the tree's truth table, a rotate written as two shifts and an or is one
// vprold or vprolq, and i32x4.add of i32x4.dot_i16x8_s is one vpdpwssd. Each fires exactly when its pattern
// and its features match, never folding a node of another use; the immediates are checked against the Wasm
// kernels by emulating the instruction, which needs no AVX-512 host; the fused code is run at every tier the
// host runs (D27: a tier the host lacks is skipped with its missing features named).

#include <core/Utils.hpp>

#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/LoweringVector.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::binary::Opcode;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::x86_64::BitwiseInput;
using isoline::compiler::x86_64::BitwiseInputKind;
using isoline::compiler::x86_64::BitwiseNode;
using isoline::compiler::x86_64::BitwiseOperation;
using isoline::compiler::x86_64::BitwiseOperationTable;
using isoline::compiler::x86_64::BitwiseTree;
using isoline::compiler::x86_64::MaxBitwiseLeaves;
using isoline::compiler::x86_64::MaxBitwiseNodes;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::ternaryLogicImmediate;
using isoline::compiler::x86_64::testing::atTiers;
using isoline::compiler::x86_64::testing::BothModes;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::compiler::x86_64::testing::TierRun;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// The Wasm opcode of each BitwiseOperation, in its order: what the scalar evaluation runs.
constexpr auto BitwiseOpcodes = std::to_array<Opcode>(
    { Opcode::V128Not, Opcode::V128And, Opcode::V128Andnot, Opcode::V128Or, Opcode::V128Xor });

static_assert(BitwiseOpcodes.size() == BitwiseOperationTable.size());

/// vpternlogd of @p immediate over A, B and C (Intel SDM, VPTERNLOGD): each result bit the immediate's bit at
/// A·4 + B·2 + C of the sources' bits there.
[[nodiscard]] constexpr uint64_t ternaryLogicOf(uint8_t immediate,
                                                uint64_t a,
                                                uint64_t b,
                                                uint64_t c) noexcept
{
    auto result = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, 8U))
    {
        if ((immediate & (1U << index)) == 0)
            continue;
        auto const pick = [](unsigned bit, uint64_t value) {
            return bit != 0 ? value : ~value;
        };
        result |= pick(index & 4U, a) & pick(index & 2U, b) & pick(index & 1U, c);
    }
    return result;
}

/// vpternlogd of @p immediate over @p a, @p b and @p c, lane by lane.
[[nodiscard]] V128 ternaryLogicOf(uint8_t immediate, V128 a, V128 b, V128 c) noexcept
{
    auto result = V128 {};
    for (auto const half: { 0U, 1U })
        result.lanes[half] = ternaryLogicOf(immediate, a.lanes[half], b.lanes[half], c.lanes[half]);
    return result;
}

/// @p tree evaluated by the Wasm kernels of its operations on @p leaves.
[[nodiscard]] V128 evaluated(BitwiseTree const& tree, std::span<V128 const, MaxBitwiseLeaves> leaves)
{
    auto values = std::array<V128, MaxBitwiseNodes> {};
    auto const valueOf = [&](BitwiseInput input) {
        return input.kind == BitwiseInputKind::Leaf ? leaves[input.index] : values[input.index];
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { tree.count }))
    {
        auto const& node = tree.nodes[index];
        auto const opcode = BitwiseOpcodes[static_cast<std::size_t>(node.operation)];
        values[index] = node.operation == BitwiseOperation::Not
                            ? isoline::numerics::simdUnaryKernel(opcode)(valueOf(node.inputs[0]))
                            : isoline::numerics::simdBinaryKernel(opcode)(valueOf(node.inputs[0]),
                                                                          valueOf(node.inputs[1]));
    }
    return values[tree.count - 1U];
}

/// A bitwise tree being built: its nodes, and what its root is (a leaf for a tree of none).
struct Shape
{
    std::vector<BitwiseNode> nodes; ///< Each after the nodes it reads.
    BitwiseInput root;              ///< The root: a leaf, or the last node.
};

/// @p input of a shape moved past @p offset nodes: a node's index shifted, a leaf's kept.
[[nodiscard]] constexpr BitwiseInput shifted(BitwiseInput input, std::size_t offset) noexcept
{
    if (input.kind == BitwiseInputKind::Leaf)
        return input;
    return BitwiseInput { .kind = BitwiseInputKind::Node,
                          .index = static_cast<uint8_t>(input.index + offset) };
}

/// The shape of @p operation over @p left and @p right: their nodes in turn, then its own. Not reads only
/// @p left; its right is the empty shape of leaf 0, which adds no node.
[[nodiscard]] Shape combined(BitwiseOperation operation, Shape const& left, Shape const& right)
{
    auto shape = Shape { .nodes = left.nodes, .root = {} };
    for (auto node: right.nodes)
    {
        for (auto& input: node.inputs)
            input = shifted(input, left.nodes.size());
        shape.nodes.push_back(node);
    }
    shape.nodes.push_back(BitwiseNode { .operation = operation,
                                        .inputs = { left.root, shifted(right.root, left.nodes.size()) } });
    shape.root = BitwiseInput { .kind = BitwiseInputKind::Node,
                                .index = static_cast<uint8_t>(shape.nodes.size() - 1) };
    return shape;
}

/// Every shape of exactly @p size nodes over three leaves, from the shapes of every smaller size: a Not of
/// one of size − 1, and each binary operation of two whose sizes sum to size − 1. @p visit is given each.
template <typename Visit>
void eachShapeOf(std::size_t size, std::span<std::vector<Shape> const> smaller, Visit const& visit)
{
    for (auto const& row: BitwiseOperationTable)
    {
        if (row.arity == 1)
        {
            for (auto const& operand: smaller[size - 1])
                visit(combined(row.bitwise, operand, smaller[0].front()));
            continue;
        }
        for (auto const leftSize: std::views::iota(std::size_t { 0 }, size))
            for (auto const& left: smaller[leftSize])
                for (auto const& right: smaller[size - 1 - leftSize])
                    visit(combined(row.bitwise, left, right));
    }
}

/// @p shape as a BitwiseTree.
[[nodiscard]] BitwiseTree treeOf(Shape const& shape)
{
    REQUIRE(shape.nodes.size() <= MaxBitwiseNodes);
    auto tree = BitwiseTree { .count = static_cast<uint8_t>(shape.nodes.size()) };
    std::ranges::copy(shape.nodes, tree.nodes.begin());
    return tree;
}

/// A random vector of @p random.
[[nodiscard]] V128 randomVector(std::mt19937_64& random)
{
    return V128 { .lanes = { random(), random() } };
}

/// The SimdTierTable row named @p name.
[[nodiscard]] SimdTierRow const& tierNamed(std::string_view name)
{
    auto const tier = std::ranges::find(SimdTierTable, name, &SimdTierRow::name);
    REQUIRE(tier != SimdTierTable.end());
    return *tier;
}

/// The binary of @p wat.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The selection of @p wat's function 0 at @p features in Production mode.
[[nodiscard]] auto selectionAt(std::string_view wat, CpuFeatures features)
{
    auto options = simdSelection(features);
    options.translation.mode = ExecutionMode::Production;
    return selectOf(bytesOf(wat), options);
}

/// The immediates of every @p form instruction of @p selected's function, in order: each its last operand.
template <typename Selected>
[[nodiscard]] std::vector<int64_t> immediatesOf(Selected const& selected, Mnemonic form)
{
    auto const& function = *selected.function;
    auto immediates = std::vector<int64_t> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            if (function.instruction(index).opcode != isoline::compiler::x86_64::opcodeOf(form))
                continue;
            auto const operands = function.operands(index);
            REQUIRE_FALSE(operands.empty());
            immediates.push_back(std::get<isoline::compiler::machine::Immediate>(operands.back()).value);
        }
    return immediates;
}

/// How many @p form instructions @p names holds.
[[nodiscard]] std::size_t countOf(std::vector<std::string_view> const& names, Mnemonic form)
{
    return static_cast<std::size_t>(
        std::ranges::count(names, isoline::compiler::x86_64::encodingRow(form).name));
}

/// A function of three v128 parameters returning @p body.
[[nodiscard]] std::string functionOf(std::string_view body)
{
    return std::format("(module (func (param v128 v128 v128) (result v128) {}))", body);
}

} // namespace

TEST_CASE("TernaryLogic.immediateMatchesEveryTree")
{
    // Every tree of at most four nodes over at most three leaves: vpternlogd of its immediate, emulated,
    // equals the tree's evaluation by the Wasm kernels on random vectors. Leaves numbered in any order (the
    // selector numbers them in first-use order; the immediate must not care).
    auto random = std::mt19937_64 { Catch::getSeed() };
    auto shapes = std::vector<std::vector<Shape>>(MaxBitwiseNodes);
    for (auto const leaf: std::views::iota(uint8_t { 0 }, static_cast<uint8_t>(MaxBitwiseLeaves)))
        shapes[0].push_back(
            Shape { .nodes = {}, .root = BitwiseInput { .kind = BitwiseInputKind::Leaf, .index = leaf } });
    auto checked = std::size_t { 0 };
    auto failed = std::size_t { 0 };
    auto const check = [&](Shape const& shape) {
        auto const tree = treeOf(shape);
        auto const immediate = ternaryLogicImmediate(tree);
        for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        {
            auto const leaves =
                std::array { randomVector(random), randomVector(random), randomVector(random) };
            auto const expected = evaluated(tree, leaves);
            auto const actual = ternaryLogicOf(immediate, leaves[0], leaves[1], leaves[2]);
            if (actual.lanes != expected.lanes)
                ++failed;
        }
        ++checked;
    };
    for (auto const size: std::views::iota(std::size_t { 1 }, MaxBitwiseNodes + 1))
        eachShapeOf(size, shapes, [&](Shape const& shape) {
            check(shape);
            if (size < MaxBitwiseNodes)
                shapes[size].push_back(shape);
        });
    // T(n) = T(n−1) + 4·Σ T(i)·T(n−1−i), T(0) = 3: 39, 975, 30'459 and 1'065'675 trees.
    CHECK(checked == 39 + 975 + 30'459 + 1'065'675);
    CHECK(failed == 0);
    // Spot values: a leaf alone, its complement, bitselect's shape.
    auto const leaf = [](uint8_t index) {
        return BitwiseInput { .kind = BitwiseInputKind::Leaf, .index = index };
    };
    CHECK(ternaryLogicImmediate(BitwiseTree {
              .nodes = { BitwiseNode { .operation = BitwiseOperation::Not, .inputs = { leaf(1), leaf(1) } } },
              .count = 1 })
          == 0x33);
    CHECK(ternaryLogicImmediate(BitwiseTree {
              .nodes = { BitwiseNode { .operation = BitwiseOperation::Xor, .inputs = { leaf(0), leaf(2) } } },
              .count = 1 })
          == 0x5A);
}

TEST_CASE("X86_64Simd.ternlogFusesBitwiseTrees")
{
    // A tree of two or more nodes over at most three leaves is one vpternlogd at the AVX-512 tiers, its
    // interior nodes folded; below them, and for a single node, its operations keep their own rows.
    auto const wat = functionOf("(v128.xor (v128.and (local.get 0) (local.get 1)) (local.get 2))");
    for (auto const& tier: SimdTierTable)
    {
        INFO("tier " << tier.name);
        auto const selected = selectionAt(wat, tier.features);
        auto const names = namesOf(*selected->function);
        auto const isAvx512 = tier.features.containsAll(isoline::compiler::x86_64::requirements::Avx512);
        CHECK(selected->statistics.hitsOf(SelectionRowId::V128XorTernaryLogicAvx512) == (isAvx512 ? 1U : 0U));
        CHECK(countOf(names, Mnemonic::VpternlogdRRRI) == (isAvx512 ? 1U : 0U));
        if (!isAvx512)
            continue;
        CHECK(selected->statistics.hitsOf(SelectionRowId::V128AndAvx) == 0);
        // (A ∧ B) ⊕ C: (0xF0 ∧ 0xCC) ⊕ 0xAA.
        CHECK(immediatesOf(*selected, Mnemonic::VpternlogdRRRI) == std::vector<int64_t> { 0x6A });
    }
    // One node alone is its own row: vpand is already one instruction.
    auto const single =
        selectionAt(functionOf("(v128.and (local.get 0) (local.get 1))"), tierNamed("AVX-512").features);
    CHECK(single->statistics.hitsOf(SelectionRowId::V128AndTernaryLogicAvx512) == 0);
    CHECK(single->statistics.hitsOf(SelectionRowId::V128AndAvx) == 1);
    // A not of an or of an andnot: three nodes, every root kind.
    auto const deep = selectionAt(
        functionOf("(v128.not (v128.or (v128.andnot (local.get 0) (local.get 1)) (local.get 2)))"),
        tierNamed("AVX-512").features);
    CHECK(deep->statistics.hitsOf(SelectionRowId::V128NotTernaryLogicAvx512) == 1);
    CHECK(countOf(namesOf(*deep->function), Mnemonic::VpternlogdRRRI) == 1);
    // ¬((A ∧ ¬B) ∨ C).
    CHECK(immediatesOf(*deep, Mnemonic::VpternlogdRRRI)
          == std::vector<int64_t> { static_cast<uint8_t>(~((0xF0U & ~0xCCU) | 0xAAU)) });
}

TEST_CASE("X86_64Simd.ternlogNeverDuplicatesASharedNode")
{
    // An interior node of another use is a leaf, never folded: it is computed once by its own row, and the
    // tree reads it.
    auto const features = tierNamed("AVX-512").features;
    auto const shared = selectionAt("(module (func (param v128 v128 v128) (result v128) (local v128)"
                                    " (local.set 3 (v128.and (local.get 0) (local.get 1)))"
                                    " (v128.or (v128.xor (local.get 3) (local.get 2)) (local.get 3))))",
                                    features);
    auto const names = namesOf(*shared->function);
    INFO(isoline::compiler::x86_64::testing::joined(names));
    CHECK(shared->statistics.hitsOf(SelectionRowId::V128AndAvx) == 1);
    CHECK(shared->statistics.hitsOf(SelectionRowId::V128OrTernaryLogicAvx512) == 1);
    CHECK(shared->statistics.hitsOf(SelectionRowId::V128XorAvx) == 0);
    CHECK(countOf(names, Mnemonic::VpternlogdRRRI) == 1);
    // Its leaves in first-use order: the shared and (A), then c (B): (A ⊕ B) ∨ A.
    CHECK(immediatesOf(*shared, Mnemonic::VpternlogdRRRI)
          == std::vector<int64_t> { (0xF0U ^ 0xCCU) | 0xF0U });
    // A fourth distinct leaf stops the tree: the second and is its own row.
    auto const wide = selectionAt(
        "(module (func (param v128 v128 v128 v128) (result v128)"
        " (v128.xor (v128.and (local.get 0) (local.get 1)) (v128.and (local.get 2) (local.get 3)))))",
        features);
    CHECK(wide->statistics.hitsOf(SelectionRowId::V128XorTernaryLogicAvx512) == 1);
    CHECK(wide->statistics.hitsOf(SelectionRowId::V128AndAvx) == 1);
}

TEST_CASE("X86_64Simd.rotatesFuseOnlyWhenCountsSumToTheWidth")
{
    // or(shl(x, c), shr_u(x, w − c)) is vprold or vprolq by c, in either order and with counts read modulo
    // the width; counts summing to anything else, or a shift of another use, keep the three rows.
    auto const features = tierNamed("AVX-512").features;
    auto const rotate = [](std::string_view lanes, uint32_t left, uint32_t right, bool isSwapped = false) {
        auto const shl = std::format("({}.shl (local.get 0) (i32.const {}))", lanes, left);
        auto const shr = std::format("({}.shr_u (local.get 0) (i32.const {}))", lanes, right);
        return functionOf(std::format("(v128.or {} {})", isSwapped ? shr : shl, isSwapped ? shl : shr));
    };
    SECTION("i32x4 by 7 and 25 fuses; by 7 and 24 does not")
    {
        auto const fused = selectionAt(rotate("i32x4", 7, 25), features);
        CHECK(fused->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 1);
        CHECK(fused->statistics.hitsOf(SelectionRowId::I32x4ShlImmediateAvx) == 0);
        CHECK(fused->statistics.hitsOf(SelectionRowId::I32x4ShrUImmediateAvx) == 0);
        CHECK(immediatesOf(*fused, Mnemonic::VproldRRI) == std::vector<int64_t> { 7 });
        auto const unfused = selectionAt(rotate("i32x4", 7, 24), features);
        CHECK(unfused->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        CHECK(unfused->statistics.hitsOf(SelectionRowId::V128OrTernaryLogicAvx512) == 0);
        CHECK(unfused->statistics.hitsOf(SelectionRowId::V128OrAvx) == 1);
        CHECK(countOf(namesOf(*unfused->function), Mnemonic::VproldRRI) == 0);
    }
    SECTION("the shr_u first, and counts modulo the width")
    {
        auto const swapped = selectionAt(rotate("i32x4", 7, 25, true), features);
        CHECK(immediatesOf(*swapped, Mnemonic::VproldRRI) == std::vector<int64_t> { 7 });
        auto const wrapped = selectionAt(rotate("i32x4", 39, 57), features);
        CHECK(immediatesOf(*wrapped, Mnemonic::VproldRRI) == std::vector<int64_t> { 7 });
        auto const zero = selectionAt(rotate("i32x4", 0, 32), features);
        CHECK(zero->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
    }
    SECTION("i64x2 by 12 and 52 is vprolq; i64x2 counts never make vprold")
    {
        auto const fused = selectionAt(rotate("i64x2", 12, 52), features);
        CHECK(fused->statistics.hitsOf(SelectionRowId::V128OrRotateQuadwordsAvx512) == 1);
        CHECK(immediatesOf(*fused, Mnemonic::VprolqRRI) == std::vector<int64_t> { 12 });
        auto const words = selectionAt(rotate("i64x2", 7, 25), features);
        CHECK(words->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        CHECK(words->statistics.hitsOf(SelectionRowId::V128OrRotateQuadwordsAvx512) == 0);
    }
    SECTION("a shift of another use, a shift of another vector, and below AVX-512")
    {
        auto const reused = selectionAt(
            "(module (func (param v128 v128 v128) (result v128) (local v128)"
            " (local.set 3 (i32x4.shl (local.get 0) (i32.const 7)))"
            " (v128.xor (v128.or (local.get 3) (i32x4.shr_u (local.get 0) (i32.const 25))) (local.get 3))))",
            features);
        CHECK(reused->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        auto const apart = selectionAt(functionOf("(v128.or (i32x4.shl (local.get 0) (i32.const 7)) "
                                                  "(i32x4.shr_u (local.get 1) (i32.const 25)))"),
                                       features);
        CHECK(apart->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        auto const leftOnly = selectionAt(functionOf("(v128.or (i32x4.shl (local.get 0) (i32.const 7))"
                                                     " (i32x4.shl (local.get 0) (i32.const 25)))"),
                                          features);
        CHECK(leftOnly->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        // A count no constant gives, of either shift.
        for (auto const& [left, right]: { std::pair { "(local.get 1)", "(i32.const 25)" },
                                          std::pair { "(i32.const 7)", "(local.get 1)" } })
        {
            INFO("by " << left << " and " << right);
            auto const variable = selectionAt(
                std::format("(module (func (param v128 i32) (result v128)"
                            " (v128.or (i32x4.shl (local.get 0) {}) (i32x4.shr_u (local.get 0) {}))))",
                            left,
                            right),
                features);
            CHECK(variable->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
        }
        auto const avx2 = selectionAt(rotate("i32x4", 7, 25), tierNamed("AVX2").features);
        CHECK(avx2->statistics.hitsOf(SelectionRowId::V128OrRotateWordsAvx512) == 0);
    }
    SECTION("every count's immediate rotates as the shifts do")
    {
        // The selected immediate, emulated as vprol, against the Wasm kernels' or of the two shifts.
        auto random = std::mt19937_64 { Catch::getSeed() };
        for (auto const& [lanes, width, form]: { std::tuple { "i32x4", 32U, Mnemonic::VproldRRI },
                                                 std::tuple { "i64x2", 64U, Mnemonic::VprolqRRI } })
            for (auto const count: std::views::iota(1U, width))
            {
                INFO(lanes << " by " << count);
                auto const selected = selectionAt(rotate(lanes, count, width - count), features);
                auto const immediates = immediatesOf(*selected, form);
                REQUIRE(immediates.size() == 1);
                auto const by = static_cast<unsigned>(immediates.front());
                auto const vector = randomVector(random);
                auto rotated = V128 {};
                for (auto const half: { 0U, 1U })
                    rotated.lanes[half] =
                        width == 64
                            ? std::rotl(vector.lanes[half], static_cast<int>(by))
                            : uint64_t { std::rotl(static_cast<uint32_t>(vector.lanes[half]),
                                                   static_cast<int>(by)) }
                                  | (uint64_t { std::rotl(static_cast<uint32_t>(vector.lanes[half] >> 32U),
                                                          static_cast<int>(by)) }
                                     << 32U);
                auto const shl = width == 64 ? Opcode::I64x2Shl : Opcode::I32x4Shl;
                auto const shr = width == 64 ? Opcode::I64x2ShrU : Opcode::I32x4ShrU;
                auto const expected = isoline::numerics::simdBinaryKernel(Opcode::V128Or)(
                    isoline::numerics::simdShiftKernel(shl)(vector, count),
                    isoline::numerics::simdShiftKernel(shr)(vector, width - count));
                CHECK(rotated.lanes == expected.lanes);
            }
    }
}

namespace
{

/// vpdpwssd's dword lanes (Intel SDM, VPDPWSSD): each of @p c plus the two signed word products of @p a and
/// @p b in it, the sums wrapping modulo 2^32.
[[nodiscard]] V128 dotAccumulateOf(V128 c, V128 a, V128 b) noexcept
{
    auto const wordOf = [](V128 vector, unsigned word) {
        return static_cast<int16_t>(vector.lanes[word / 4] >> (16U * (word % 4)));
    };
    auto result = V128 {};
    for (auto const dword: std::views::iota(0U, 4U))
    {
        auto const lane = static_cast<uint32_t>(c.lanes[dword / 2] >> (32U * (dword % 2)));
        auto const first =
            static_cast<int32_t>(wordOf(a, 2 * dword)) * static_cast<int32_t>(wordOf(b, 2 * dword));
        auto const second = static_cast<int32_t>(wordOf(a, (2 * dword) + 1))
                            * static_cast<int32_t>(wordOf(b, (2 * dword) + 1));
        auto const sum = lane + static_cast<uint32_t>(first) + static_cast<uint32_t>(second);
        result.lanes[dword / 2] |= uint64_t { sum } << (32U * (dword % 2));
    }
    return result;
}

/// Edge vectors of i16 lanes: every word −32768, 32767, −1, 0 or 1, and mixes of them.
[[nodiscard]] std::vector<V128> halfwordEdges()
{
    auto vectors = std::vector<V128> {};
    for (auto const word: std::to_array<uint16_t>({ 0x8000, 0x7FFF, 0xFFFF, 0x0000, 0x0001 }))
    {
        auto const repeated = uint64_t { word } * 0x0001'0001'0001'0001ULL;
        vectors.push_back(V128 { .lanes = { repeated, repeated } });
    }
    vectors.push_back(V128 { .lanes = { 0x7FFF'8000'0001'8000ULL, 0x8000'FFFF'7FFF'0000ULL } });
    return vectors;
}

} // namespace

TEST_CASE("X86_64Simd.dotAccumulateFusesExactly")
{
    // i32x4.add(i32x4.dot_i16x8_s(a, b), c) is one vpdpwssd where VNNI is (the AVX-512 full tier), and the
    // add and the dot keep their rows elsewhere or where the dot has another use. vpdpwssd wraps as the
    // unfused pair does, also at −32768 · −32768 + −32768 · −32768 = 2^31, which wraps to −2^31 in both.
    auto const wat = functionOf("(i32x4.add (i32x4.dot_i16x8_s (local.get 0) (local.get 1)) (local.get 2))");
    auto const full = selectionAt(wat, tierNamed("AVX-512 full").features);
    auto const names = namesOf(*full->function);
    CHECK(full->statistics.hitsOf(SelectionRowId::I32x4AddDotAvx512Vnni) == 1);
    CHECK(full->statistics.hitsOf(SelectionRowId::I32x4DotI16x8SAvx) == 0);
    CHECK(countOf(names, Mnemonic::VpdpwssdRRR) == 1);
    CHECK(countOf(names, Mnemonic::VpmaddwdRRR) == 0);
    auto const swapped =
        selectionAt(functionOf("(i32x4.add (local.get 2) (i32x4.dot_i16x8_s (local.get 0) (local.get 1)))"),
                    tierNamed("AVX-512 full").features);
    CHECK(swapped->statistics.hitsOf(SelectionRowId::I32x4AddDotAvx512Vnni) == 1);
    auto const withoutVnni = selectionAt(wat, tierNamed("AVX-512").features);
    CHECK(withoutVnni->statistics.hitsOf(SelectionRowId::I32x4AddDotAvx512Vnni) == 0);
    CHECK(withoutVnni->statistics.hitsOf(SelectionRowId::I32x4DotI16x8SAvx) == 1);
    auto const reused = selectionAt("(module (func (param v128 v128 v128) (result v128) (local v128)"
                                    " (local.set 3 (i32x4.dot_i16x8_s (local.get 0) (local.get 1)))"
                                    " (v128.xor (i32x4.add (local.get 3) (local.get 2)) (local.get 3))))",
                                    tierNamed("AVX-512 full").features);
    CHECK(reused->statistics.hitsOf(SelectionRowId::I32x4AddDotAvx512Vnni) == 0);
    // AVX-VNNI's VEX vpdpwssd where AVX-VNNI is, with AVX-512 VNNI or without (D23: the VEX form is
    // preferred, being shorter), on xmm0-15; neither row without a VNNI.
    for (auto const& tier: { tierNamed("AVX2"), tierNamed("AVX-512"), tierNamed("AVX-512 full") })
    {
        INFO(tier.name << " with AVX-VNNI");
        auto const vex = selectionAt(wat, tier.features.with(CpuFeature::AvxVnni));
        auto const vexNames = namesOf(*vex->function);
        CHECK(vex->statistics.hitsOf(SelectionRowId::I32x4AddDotAvxVnni) == 1);
        CHECK(vex->statistics.hitsOf(SelectionRowId::I32x4AddDotAvx512Vnni) == 0);
        CHECK(countOf(vexNames, Mnemonic::VpdpwssdVexRRR) == 1);
        CHECK(countOf(vexNames, Mnemonic::VpdpwssdRRR) == 0);
        CHECK(countOf(vexNames, Mnemonic::VpmaddwdRRR) == 0);
    }
    CHECK(selectionAt(wat, tierNamed("AVX2").features)->statistics.hitsOf(SelectionRowId::I32x4AddDotAvxVnni)
          == 0);
    CHECK(full->statistics.hitsOf(SelectionRowId::I32x4AddDotAvxVnni) == 0);
    // vpdpwssd, emulated, against the kernels of the pair it fuses, at the halfword edges.
    auto const edges = halfwordEdges();
    auto const dot = isoline::numerics::simdBinaryKernel(Opcode::I32x4DotI16x8S);
    auto const add = isoline::numerics::simdBinaryKernel(Opcode::I32x4Add);
    for (auto const a: edges)
        for (auto const b: edges)
            for (auto const c: edges)
                CHECK(dotAccumulateOf(c, a, b).lanes == add(dot(a, b), c).lanes);
    auto const minimum = edges.front();
    CHECK(dotAccumulateOf(V128 {}, minimum, minimum).lanes
          == std::array<uint64_t, 2> { 0x8000'0000'8000'0000ULL, 0x8000'0000'8000'0000ULL });
}

TEST_CASE("X86_64Simd.fusionsRunAsTheirKernels")
{
    // Each fusion at every tier the host runs, against the unfused kernels on edges and random vectors: the
    // AVX-512 tiers fuse, and the dot-accumulate with AVX-VNNI's VEX vpdpwssd beside AVX2 or AVX-512 full,
    // the others are the reference. Needs an x86-64 host (AVX-512 for the fused tiers, or Intel SDE: sde64
    // -icx); elsewhere every tier is compiled and none run.
    auto const module = moduleOf(
        "(module"
        " (func (param v128 v128 v128) (result v128)"
        "  (v128.not (v128.or (v128.andnot (local.get 0) (local.get 1)) (v128.xor (local.get 2) (local.get "
        "0)))))"
        " (func (param v128 v128 v128) (result v128)"
        "  (v128.or (i32x4.shl (local.get 0) (i32.const 7)) (i32x4.shr_u (local.get 0) (i32.const 25))))"
        " (func (param v128 v128 v128) (result v128)"
        "  (v128.or (i64x2.shr_u (local.get 0) (i32.const 52)) (i64x2.shl (local.get 0) (i32.const 12))))"
        " (func (param v128 v128 v128) (result v128)"
        "  (i32x4.add (i32x4.dot_i16x8_s (local.get 0) (local.get 1)) (local.get 2))))");
    auto random = std::mt19937_64 { Catch::getSeed() };
    auto vectors = halfwordEdges();
    for ([[maybe_unused]] auto const round: std::views::iota(0, 8))
        vectors.push_back(randomVector(random));
    auto const expectedOf = [](uint32_t function, V128 a, V128 b, V128 c) {
        auto const binary = [](Opcode opcode) {
            return isoline::numerics::simdBinaryKernel(opcode);
        };
        auto const shift = [](Opcode opcode, V128 vector, uint32_t count) {
            return isoline::numerics::simdShiftKernel(opcode)(vector, count);
        };
        switch (function)
        {
            case 0:
                return isoline::numerics::simdUnaryKernel(Opcode::V128Not)(
                    binary(Opcode::V128Or)(binary(Opcode::V128Andnot)(a, b), binary(Opcode::V128Xor)(c, a)));
            case 1:
                return binary(Opcode::V128Or)(shift(Opcode::I32x4Shl, a, 7), shift(Opcode::I32x4ShrU, a, 25));
            case 2:
                return binary(Opcode::V128Or)(shift(Opcode::I64x2ShrU, a, 52),
                                              shift(Opcode::I64x2Shl, a, 12));
            default: return binary(Opcode::I32x4Add)(binary(Opcode::I32x4DotI16x8S)(a, b), c);
        }
    };
    // SimdTierTable's tiers, and AVX2's and AVX-512 full's with AVX-VNNI, whose VEX vpdpwssd is no tier's.
    auto tiers = std::vector<SimdTierRow> { SimdTierTable.begin(), SimdTierTable.end() };
    tiers.push_back(SimdTierRow { .name = "AVX2 with AVX-VNNI",
                                  .features = tierNamed("AVX2").features.with(CpuFeature::AvxVnni) });
    tiers.push_back(SimdTierRow { .name = "AVX-512 full with AVX-VNNI",
                                  .features = tierNamed("AVX-512 full").features.with(CpuFeature::AvxVnni) });
    auto const runTier = [&](TierRun const& run) {
        for (auto const function: std::views::iota(0U, 4U))
            for (auto const a: vectors)
                for (auto const b: vectors)
                {
                    auto const c = vectors[(function + 3) % vectors.size()];
                    auto const result = run.instance.call(function, std::vector<Value> { a, b, c });
                    REQUIRE(result.has_value());
                    CHECK(std::get<V128>(result->front()).lanes == expectedOf(function, a, b, c).lanes);
                }
    };
    atTiers(module, BothModes, runTier, {}, tiers);
}
