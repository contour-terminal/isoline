// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/OpcodeRowModules.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

// One generated module per row of the opcode table (testing/OpcodeRowModules.hpp): each row's
// instruction must decode to that row, validate with the operand and result types its row names, and
// run. A Special row without a fixture fails the test, so a new instruction lands with its module.
// Running it proves the interpreter has a case or a table row for it: one without ends the process.

using isoline::FeatureSet;
using isoline::binary::atomicAccessOf;
using isoline::binary::DecodeLimits;
using isoline::binary::decodeModule;
using isoline::binary::I32;
using isoline::binary::Instruction;
using isoline::binary::memoryAccessOf;
using isoline::binary::OpcodeSignature;
using isoline::binary::OpcodeTable;
using isoline::binary::testing::fixtureOf;
using isoline::binary::testing::fixtureOfSignature;
using isoline::binary::testing::fixtures;
using isoline::binary::testing::isGarbageCollectionRow;
using isoline::binary::testing::isThreadsRow;
using isoline::binary::testing::moduleOf;
using isoline::validate::ValidatedModule;
using isoline::validate::validateModule;

TEST_CASE("Opcode.everyRowDecodes")
{
    auto const features = FeatureSet::all();
    auto specialRows = std::size_t { 0 };
    for (auto const& row: OpcodeTable)
    {
        INFO(row.text);
        if (row.signature == OpcodeSignature::Special && memoryAccessOf(row.opcode) == nullptr
            && atomicAccessOf(row.opcode) == nullptr)
            ++specialRows;
        // GC's rows run on the reference interpreter from P20 Task 12 (Opcode.everyGcRowExecutes), threads'
        // validated from P21 Task 3 on and run from Task 9; the binary format's suites take them now.
        if (isGarbageCollectionRow(row.opcode) || isThreadsRow(row.opcode))
            continue;
        auto const fixture = fixtureOf(row);
        auto validated = ValidatedModule::load(moduleOf(fixture).build(), features, DecodeLimits {});
        REQUIRE(validated.has_value());
        auto const& module = (*validated)->module();
        REQUIRE(module.code.size() == 2);
        // A fixed-signature row's instruction directly follows the local.get of each operand, so it must
        // decode as that very row; a fixture's is somewhere in its body.
        auto const& body = module.code[1].body;
        if (row.signature != OpcodeSignature::Special)
        {
            CHECK(body.at(fixture.params.size()).opcode == row.opcode);
        }
        else
        {
            // The fixture's own instruction, not the final end every body has.
            auto const own = std::span { body }.first(body.size() - 1);
            CHECK(std::ranges::find(own, row.opcode, &Instruction::opcode) != own.end());
        }

        // Any end of its own will do (results, a trap or an exception): only a missing case aborts.
        auto allocator = isoline::runtime::HeapMemoryAllocator {};
        auto store = isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                               isoline::runtime::StoreServices { .allocator = allocator } };
        auto interpreter = isoline::reference::ReferenceInterpreter {};
        auto const instance = isoline::runtime::instantiate(store, interpreter, std::move(*validated), {});
        REQUIRE(instance.has_value());
        auto const function = store.moduleInstance(*instance).functions.at(1);
        auto args = std::vector<isoline::runtime::Value> {};
        // The params name the module's types: a null of one is its composite kind's.
        auto const kinds = isoline::runtime::SectionKinds { store.moduleInstance(*instance).module->types };
        std::ranges::transform(
            fixture.params, std::back_inserter(args), [&kinds](isoline::binary::ValueType const& type) {
                return isoline::runtime::defaultValue(type, kinds);
            });
        auto results = std::vector<isoline::runtime::Value>(fixture.results.size());
        // Its arguments are its params' defaults, so the call always enters and the row runs.
        CHECK(isoline::runtime::invokeChecked(store, interpreter, function, args, results).entry
              == isoline::runtime::Entry::Entered);
    }
    // Every fixture serves a row: none is left over from an instruction since removed.
    CHECK(fixtures().size() == specialRows);
}

namespace
{

/// moduleOf(@p fixture) with its types in one recursion group: a GC row's function type names the context's
/// GC types (garbageCollectionContextTypes()), which moduleOf() appends after it, a forward reference only a
/// recursion group admits. The decoding suites read moduleOf()'s; validation needs this one.
[[nodiscard]] isoline::binary::testing::ModuleBuilder recursiveModuleOf(
    isoline::binary::testing::OpcodeRowFixture const& fixture)
{
    using isoline::binary::testing::encodeU32;
    using isoline::binary::testing::encodeValueType;
    auto const vectorOf = [](std::vector<isoline::binary::ValueType> const& types) {
        auto bytes = encodeU32(static_cast<uint32_t>(types.size()));
        for (auto const& type: types)
            std::ranges::copy(encodeValueType(type), std::back_inserter(bytes));
        return bytes;
    };
    auto const& context = isoline::binary::testing::garbageCollectionContextTypes();
    auto group =
        std::vector<uint8_t> { 0x4E, static_cast<uint8_t>(2 + context.size()), 0x60, 0x00, 0x00, 0x60 };
    std::ranges::copy(vectorOf(fixture.params), std::back_inserter(group));
    std::ranges::copy(vectorOf(fixture.results), std::back_inserter(group));
    for (auto const& type: context)
        std::ranges::copy(type, std::back_inserter(group));
    constexpr auto PassiveFuncRefsOfFunction0 = std::array<uint8_t, 4> { 0x01, 0x00, 0x01, 0x00 };
    constexpr auto PassiveEmptyData = std::array<uint8_t, 2> { 0x01, 0x00 };
    auto const onePage = isoline::binary::Limits { .min = 1, .max = std::nullopt };
    auto builder = isoline::binary::testing::ModuleBuilder {};
    builder.typeEntry(group)
        .function(0, {}, {})
        .function(1, {}, fixture.body)
        .table(isoline::binary::TableType { .element = isoline::binary::FuncRef, .limits = onePage })
        .memory(onePage)
        .global(isoline::binary::GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Var },
                { 0x41, 0x00 })
        .tag(0)
        .element({ PassiveFuncRefsOfFunction0.begin(), PassiveFuncRefsOfFunction0.end() })
        .dataCount(1)
        .data({ PassiveEmptyData.begin(), PassiveEmptyData.end() });
    return builder;
}

} // namespace

TEST_CASE("Opcode.everyGcRowExecutes")
{
    // P20 Task 12: every GC row's fixture runs on the reference interpreter, which validates with garbage
    // collection runnable: its instruction has an execution (reference/Aggregates.hpp), where a missing one
    // ends the process. Any end of its own will do: results, or a trap such as a null reference's.
    auto rows = std::size_t { 0 };
    for (auto const& row: OpcodeTable)
    {
        if (!isGarbageCollectionRow(row.opcode))
            continue;
        INFO(row.text);
        ++rows;
        auto const fixture = fixtureOf(row);
        auto validated = ValidatedModule::load(recursiveModuleOf(fixture).build(),
                                               FeatureSet::all(),
                                               DecodeLimits {},
                                               isoline::validate::BodyOrder::InSectionOrder,
                                               FeatureSet::none());
        REQUIRE(validated.has_value());
        auto allocator = isoline::runtime::HeapMemoryAllocator {};
        auto store = isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                               isoline::runtime::StoreServices { .allocator = allocator } };
        auto interpreter = isoline::reference::ReferenceInterpreter {};
        auto const instance = isoline::runtime::instantiate(store, interpreter, std::move(*validated), {});
        REQUIRE(instance.has_value());
        auto const function = store.moduleInstance(*instance).functions.at(1);
        auto args = std::vector<isoline::runtime::Value> {};
        auto const kinds = isoline::runtime::SectionKinds { store.moduleInstance(*instance).module->types };
        std::ranges::transform(
            fixture.params, std::back_inserter(args), [&kinds](isoline::binary::ValueType const& type) {
                return isoline::runtime::defaultValue(type, kinds);
            });
        auto results = std::vector<isoline::runtime::Value>(fixture.results.size());
        CHECK(isoline::runtime::invokeChecked(store, interpreter, function, args, results).entry
              == isoline::runtime::Entry::Entered);
    }
    // ref.eq and the 0xFB rows: every instruction of the proposal.
    CHECK(rows == 32);
}

TEST_CASE("Opcode.everyFixedSignatureRowIsTypedByItsRow")
{
    // The module of a fixed-signature row stops validating when its function claims one more result
    // than the row pushes: the validator types the instruction by its row, not by its surroundings.
    auto const features = FeatureSet::all();
    for (auto const& row: OpcodeTable)
    {
        if (row.signature == OpcodeSignature::Special || isThreadsRow(row.opcode))
            continue;
        INFO(row.text);
        auto fixture = fixtureOfSignature(row);
        fixture.results.push_back(I32);
        auto const bytes = moduleOf(fixture).build();
        auto const module = decodeModule(bytes, features);
        REQUIRE(module.has_value());
        CHECK_FALSE(validateModule(*module, features).has_value());
    }
}
