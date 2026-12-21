// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/testing/OpcodeRowModules.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>

using isoline::binary::Opcode;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::translation::testing::instructionsOf;
using isoline::compiler::translation::testing::Options;
using isoline::compiler::translation::testing::translateOf;

namespace
{

/// One GC instruction and the operation its translation must hold.
struct GarbageCollectionRow
{
    Opcode opcode;       ///< The instruction.
    Operation operation; ///< The IR operation it translates to (among the checks around it).
};

/// Every GC instruction of Opcodes.def, by the operation that does its work (P20b Task 21).
constexpr auto GarbageCollectionRows = std::to_array<GarbageCollectionRow>({
    { .opcode = Opcode::RefEq, .operation = Operation::RefEq },
    { .opcode = Opcode::StructNew, .operation = Operation::AllocateStruct },
    { .opcode = Opcode::StructNewDefault, .operation = Operation::AllocateStruct },
    { .opcode = Opcode::StructGet, .operation = Operation::LoadField },
    { .opcode = Opcode::StructGetS, .operation = Operation::LoadField },
    { .opcode = Opcode::StructGetU, .operation = Operation::LoadField },
    { .opcode = Opcode::StructSet, .operation = Operation::StoreField },
    { .opcode = Opcode::ArrayNew, .operation = Operation::AllocateArray },
    { .opcode = Opcode::ArrayNewDefault, .operation = Operation::AllocateArray },
    { .opcode = Opcode::ArrayNewFixed, .operation = Operation::AllocateArray },
    { .opcode = Opcode::ArrayNewData, .operation = Operation::AllocateArray },
    { .opcode = Opcode::ArrayNewElem, .operation = Operation::AllocateArray },
    { .opcode = Opcode::ArrayGet, .operation = Operation::CheckArrayIndex },
    { .opcode = Opcode::ArrayGetS, .operation = Operation::CheckArrayIndex },
    { .opcode = Opcode::ArrayGetU, .operation = Operation::CheckArrayIndex },
    { .opcode = Opcode::ArraySet, .operation = Operation::CheckArrayIndex },
    { .opcode = Opcode::ArrayLen, .operation = Operation::ArrayLength },
    { .opcode = Opcode::ArrayFill, .operation = Operation::BulkArray },
    { .opcode = Opcode::ArrayCopy, .operation = Operation::BulkArray },
    { .opcode = Opcode::ArrayInitData, .operation = Operation::BulkArray },
    { .opcode = Opcode::ArrayInitElem, .operation = Operation::BulkArray },
    { .opcode = Opcode::RefTest, .operation = Operation::TestCast },
    { .opcode = Opcode::RefTestNull, .operation = Operation::TestCast },
    { .opcode = Opcode::RefCast, .operation = Operation::TestCast },
    { .opcode = Opcode::RefCastNull, .operation = Operation::TestCast },
    { .opcode = Opcode::BrOnCast, .operation = Operation::TestCast },
    { .opcode = Opcode::BrOnCastFail, .operation = Operation::TestCast },
    { .opcode = Opcode::AnyConvertExtern, .operation = Operation::ConvertView },
    { .opcode = Opcode::ExternConvertAny, .operation = Operation::ConvertView },
    { .opcode = Opcode::RefI31, .operation = Operation::RefI31 },
    { .opcode = Opcode::I31GetS, .operation = Operation::I31Get },
    { .opcode = Opcode::I31GetU, .operation = Operation::I31Get },
});

/// What a GC test translates with: the compile's features and garbage collection (compiledFeatures() holds it
/// since P20b Task 26), the opcode row module's function under test.
Options garbageCollectionOptions()
{
    auto options = Options {};
    options.codeIndex = 1;
    options.features = isoline::compiler::translatedFeatures().with(isoline::Feature::GarbageCollection);
    return options;
}

/// The translation of @p opcode's opcode row module (binary::testing::moduleOf()).
auto translatedRow(Opcode opcode, Options const& options = garbageCollectionOptions())
{
    auto const& info = isoline::binary::opcodeInfo(opcode);
    return translateOf(
        isoline::binary::testing::recursiveModuleOf(isoline::binary::testing::fixtureOf(info)).build(),
        options);
}

} // namespace

TEST_CASE("Translation.everyGcOpcodeTranslated")
{
    // One row per GC instruction of Opcodes.def, each translated into the IR and verified (translateOf(): the
    // heap-address, safepoint and barrier rules among the verifier's), its work done by its operation.
    auto covered = std::size_t { 0 };
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (!isoline::binary::testing::isGarbageCollectionRow(info.opcode))
            continue;
        INFO(info.text);
        ++covered;
        auto const row = std::ranges::find(GarbageCollectionRows, info.opcode, &GarbageCollectionRow::opcode);
        REQUIRE(row != GarbageCollectionRows.end());
        auto const translated = translatedRow(info.opcode);
        INFO((translated->error ? isoline::compiler::describe(*translated->error) : translated->text()));
        REQUIRE(translated->function.has_value());
        auto const& function = *translated->function;
        CHECK(!instructionsOf(function, row->operation).empty());
        // An allocation is always a safepoint (D5).
        for (auto const operation: { Operation::AllocateStruct, Operation::AllocateArray })
            for (auto const index: instructionsOf(function, operation))
                CHECK(function.safepointOf(function.instruction(index)).has_value());
    }
    CHECK(covered == GarbageCollectionRows.size());
}

TEST_CASE("Translation.gcOpcodesNeedTheirFeature")
{
    // Without garbage collection among translation's features, a GC instruction is refused, as a compile's
    // translation refused it until P20b Task 26 offered the feature.
    auto const translated = translatedRow(Opcode::StructNewDefault, [] {
        auto options = garbageCollectionOptions();
        options.features =
            isoline::compiler::translatedFeatures().without(isoline::Feature::GarbageCollection);
        return options;
    }());
    REQUIRE(translated->error.has_value());
    CHECK(translated->error->code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(translated->error->feature == isoline::Feature::GarbageCollection);
}

TEST_CASE("Translation.referenceStoresHaveTheirBarrier")
{
    // The write-barrier hook stands before every store of a reference (D4): array.init_elem into an array of
    // funcrefs; array.fill of an array of i32 needs none.
    auto const withBarrier = translatedRow(Opcode::ArrayInitElem);
    REQUIRE(withBarrier->function.has_value());
    auto const barriers = instructionsOf(*withBarrier->function, Operation::WriteBarrier);
    auto const bulks = instructionsOf(*withBarrier->function, Operation::BulkArray);
    REQUIRE(barriers.size() == 1);
    REQUIRE(bulks.size() == 1);
    CHECK(barriers.front() < bulks.front());
    auto const withoutBarrier = translatedRow(Opcode::ArrayFill);
    REQUIRE(withoutBarrier->function.has_value());
    CHECK(instructionsOf(*withoutBarrier->function, Operation::WriteBarrier).empty());
}

TEST_CASE("Translation.fieldReadTrapsOnNullFirst")
{
    // struct.get: the heap base, then the field's load, a null reference trapped on before the load.
    auto const translated = translatedRow(Opcode::StructGet);
    REQUIRE(translated->function.has_value());
    // The lines view the text, which outlives them.
    auto const text = translated->text();
    auto const lines = isoline::compiler::translation::testing::linesOf(text);
    auto const base = isoline::compiler::translation::testing::lineWith(lines, "heap_base");
    auto const load = isoline::compiler::translation::testing::lineWith(lines, "load_field");
    REQUIRE(base.has_value());
    REQUIRE(load.has_value());
    CHECK(*base < *load);
    // A null reference traps before the field is read.
    auto const trap = isoline::compiler::translation::testing::lineWith(lines, "trap_if");
    REQUIRE(trap.has_value());
    CHECK(*trap < *load);
}
