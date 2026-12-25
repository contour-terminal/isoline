// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/testing/AssignmentChecker.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>

namespace
{

using isoline::compiler::CompileErrorCode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CodeLabel;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::ModuleLabels;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::translation::testing::everyCompiledOpcode;
using isoline::compiler::translation::testing::Placement;
using isoline::compiler::x86_64::X64Target;
using isoline::compiler::x86_64::testing::AllFeatures;
using isoline::compiler::x86_64::testing::Optimization;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;

/// Every instruction of @p buffer's code as text, in order, the labels resolved first.
[[nodiscard]] std::vector<std::string> instructionsOf(CodeBuffer& buffer)
{
    REQUIRE(buffer.resolve().has_value());
    auto const bytes = std::span<uint8_t const> { buffer.bytes() };
    auto texts = std::vector<std::string> {};
    auto offset = std::size_t { 0 };
    while (offset < bytes.size())
    {
        auto const instruction = isoline::compiler::x86_64::decodeInstruction(bytes.subspan(offset));
        REQUIRE(instruction.has_value());
        texts.push_back(isoline::compiler::x86_64::textOf(*instruction));
        offset += instruction->length;
    }
    return texts;
}

/// Whether @p text is a call through memory, `call qword ptr [...]`, which Zen 5 microcodes.
[[nodiscard]] bool callsThroughMemory(std::string_view text)
{
    return text.starts_with("call qword ptr [");
}

} // namespace

TEST_CASE("Target.refusesAnotherArchitecture")
{
    auto const arm = X64Target::create(TargetDescription { .architecture = Architecture::Arm64 });
    REQUIRE_FALSE(arm.has_value());
    CHECK(arm.error().code == CompileErrorCode::UnsupportedTarget);
    // An arm64 feature on x86-64 names no instruction it may use.
    auto const cssc =
        X64Target::create(TargetDescription { .architecture = Architecture::X64,
                                              .features = isoline::compiler::machine::CpuFeatures {}.with(
                                                  isoline::compiler::machine::CpuFeature::Cssc) });
    REQUIRE_FALSE(cssc.has_value());
    CHECK(cssc.error().code == CompileErrorCode::UnsupportedTarget);
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
    {
        auto const target =
            X64Target::create(TargetDescription { .architecture = Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        CHECK(target->description().abi == abi);
        CHECK(target->allocatable(RegisterClass::General).size() == 12);
        CHECK(target->allocatable(RegisterClass::Float).size() == 16);
        // The host convention its ABI names, and the internal one; the stubs' rows are the host's.
        auto const host = abi == OperatingSystemAbi::Windows ? Convention::Windows64 : Convention::SystemV;
        CHECK(target->conventionRow(host).convention == host);
        CHECK(target->conventionRow(Convention::WasmInternal).convention == Convention::WasmInternal);
        CHECK(&target->conventions().host == &target->conventionRow(host));
    }
}

TEST_CASE("Target.constraintsFollowTheEncodingTable")
{
    auto const target = X64Target::create(TargetDescription {});
    REQUIRE(target.has_value());
    using isoline::compiler::x86_64::Mnemonic;
    using isoline::compiler::x86_64::opcodeOf;
    using isoline::compiler::x86_64::Pseudo;
    // div: its divisor, then rax and rdx fixed and tied; a push names no stack pointer.
    auto const divide = target->constraints(opcodeOf(Mnemonic::Div64R));
    REQUIRE(divide.size() == 3);
    CHECK(divide[1].fixed == 0);
    CHECK(divide[1].role == isoline::compiler::machine::OperandRole::UseDef);
    CHECK(divide[2].fixed == 2);
    CHECK(target->constraints(opcodeOf(Mnemonic::Push64R)).size() == 1);
    // A Wasm call's rows: the target, the bytes it pops and the callee's ContextOnReturn, six General and
    // eight Float arguments, one clobber set (not one row per register it clobbers), two General and two
    // Float results; a stub's the host's General ones. A tail call's: its four leading operands, the
    // arguments and the clobbers, no result.
    auto const direct = target->constraints(opcodeOf(Pseudo::CallDirect));
    CHECK(direct.size() == 3 + 6 + 8 + 1 + 4);
    CHECK(direct[3 + 6 + 8].role == isoline::compiler::machine::OperandRole::Clobber);
    CHECK(direct[3 + 6 + 8 + 1].fixed == 0);
    auto const tail = target->constraints(opcodeOf(Pseudo::TailCallDirect));
    CHECK(tail.size() == 4 + 6 + 8 + 1);
    CHECK(tail.back().role == isoline::compiler::machine::OperandRole::Clobber);
    auto const windows = X64Target::create(TargetDescription { .abi = OperatingSystemAbi::Windows });
    REQUIRE(windows.has_value());
    CHECK(windows->constraints(opcodeOf(Pseudo::CallStub)).size() == 1 + 4 + 1 + 1);
    CHECK(target->constraints(opcodeOf(Pseudo::CallStub)).size() == 1 + 6 + 1 + 2);
    // The countdown, the interrupt flag's address and the site, then the clobbers.
    CHECK(target->constraints(opcodeOf(Pseudo::Poll)).size() == 3 + 1);
}

TEST_CASE("Target.allocatesAndEncodesEveryOpcodeOnItsRegisterFile")
{
    // Task 10's allocator on x86-64's real register file and real operand rows (R6): every opcode sample,
    // in a function body and in a loop, selected, allocated, its assignment checked independently
    // (AssignmentChecker), encoded and resolved, under both host conventions and both feature levels.
    struct Run
    {
        std::string name;
        SelectionOptions options;
    };
    auto const runs = std::vector<Run> {
        { "System V, baseline", SelectionOptions {} },
        { "System V, every feature, optimized",
          SelectionOptions { .optimization = Optimization::Passes, .features = AllFeatures } },
        { "Microsoft x64, baseline", SelectionOptions { .abi = OperatingSystemAbi::Windows } },
    };
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    for (auto const& run: runs)
        for (auto const placement: { Placement::Body, Placement::InLoop })
            for (auto const& sample:
                 everyCompiledOpcode(placement, isoline::compiler::x86_64::testing::sampledFeatures()))
            {
                INFO(run.name << ": " << sample.info->text);
                auto const before = selectOf(sample.module, run.options);
                auto after = selectOf(sample.module, run.options);
                auto& memory = after->translated->memory;
                auto const frameCost = after->translated->module->frameCost(0);
                auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
                auto const frame = allocator.allocate(*after->function,
                                                      *after->target,
                                                      frameCost,
                                                      isoline::compiler::x86_64::testing::neverInterrupted,
                                                      *allocationArena);
                REQUIRE(frame.has_value());
                auto const checked = isoline::compiler::registerallocation::testing::checkAssignment(
                    *before->function, *after->function, *after->target, *frame, frameCost, memory);
                if (!checked)
                    FAIL_CHECK("assignment fault " << static_cast<int>(checked.error().kind)
                                                   << " at instruction "
                                                   << checked.error().instruction.value_or(~0U) << " operand "
                                                   << checked.error().operand.value_or(~0U));
                auto buffer = CodeBuffer { memory };
                auto const functions = std::vector<CodeLabel> { buffer.createLabel(), buffer.createLabel() };
                // The module's vector constants, emitted after the function as the Compiler does (P5b D11).
                auto constants = isoline::compiler::machine::VectorConstantPool { buffer, memory };
                auto const labels = ModuleLabels { .functions = functions,
                                                   .trapExit = buffer.createLabel(),
                                                   .vectorConstants = &constants };
                auto const encoded =
                    after->target->encode(*after->function,
                                          *frame,
                                          labels,
                                          buffer,
                                          isoline::compiler::x86_64::testing::neverInterrupted);
                REQUIRE(encoded.has_value());
                constants.emit();
                for (auto const label: functions)
                    buffer.bind(label);
                buffer.bind(labels.trapExit);
                CHECK(buffer.resolve().has_value());
                CHECK(buffer.offset() > 0);
            }
}

TEST_CASE("Target.encodesAJumpFromTheLastBlockOfTheLayout")
{
    // An endless loop's back-edge is the last block's jump, which has no next block to fall through to: it
    // is encoded as a jump.
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder.type(isoline::binary::FuncType { .params = {}, .results = {} });
    builder.function(0, {}, { 0x03, 0x40, 0x0C, 0x00, 0x0B });
    auto selected = selectOf(builder);
    auto const trace = isoline::compiler::x86_64::testing::encodedOf(*selected);
    CHECK(std::ranges::any_of(
        trace, [](auto const& entry) { return entry.mnemonic == isoline::compiler::x86_64::Mnemonic::Jmp; }));
}

namespace
{

/// An instruction decoded from a function's code, and where it starts.
struct Decoded
{
    std::size_t offset = 0;                                    ///< Its offset in the code.
    isoline::compiler::x86_64::DecodedInstruction instruction; ///< It.

    /// Where its label or rip-relative operand reaches.
    [[nodiscard]] int64_t target() const noexcept
    {
        return static_cast<int64_t>(offset + instruction.length) + instruction.relative;
    }
};

/// The instructions of function 0 of @p builder's module, selected, allocated and encoded, the module's
/// labels (the functions', the trap exit) bound at offset 0 before it, decoded up to its first data.
[[nodiscard]] std::vector<Decoded> decodedOf(
    isoline::compiler::translation::testing::ModuleBuilder const& builder)
{
    auto selected = selectOf(builder);
    auto& memory = selected->translated->memory;
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        }.allocate(*selected->function,
                   *selected->target,
                   selected->translated->module->frameCost(0),
                   isoline::compiler::x86_64::testing::neverInterrupted,
                   *allocationArena);
    REQUIRE(frame.has_value());
    auto buffer = CodeBuffer { memory };
    auto const functions = std::vector<CodeLabel> { buffer.createLabel(), buffer.createLabel() };
    auto const labels = ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
    for (auto const label: functions)
        buffer.bind(label);
    buffer.bind(labels.trapExit);
    REQUIRE(selected->target
                ->encode(*selected->function,
                         *frame,
                         labels,
                         buffer,
                         isoline::compiler::x86_64::testing::neverInterrupted)
                .has_value());
    REQUIRE(buffer.resolve().has_value());
    // The code up to its first data: the function's constants follow it.
    auto const ranges = buffer.dataRanges();
    auto const bytes = buffer.bytes().first(ranges.empty() ? buffer.bytes().size() : ranges.front().offset);
    auto decoded = std::vector<Decoded> {};
    auto offset = std::size_t { 0 };
    while (offset < bytes.size())
    {
        auto const instruction = isoline::compiler::x86_64::decodeInstruction(bytes.subspan(offset));
        REQUIRE(instruction.has_value());
        decoded.push_back(Decoded { .offset = offset, .instruction = *instruction });
        offset += instruction->length;
    }
    return decoded;
}

/// A module of one function of type (i32) -> () with one more i32 local and @p body, and a memory.
[[nodiscard]] isoline::compiler::translation::testing::ModuleBuilder oneFunctionOf(std::vector<uint8_t> body)
{
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder.type(isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} });
    builder.memory(isoline::binary::Limits { .min = 1, .max = std::nullopt });
    builder.function(0, { isoline::binary::I32 }, std::move(body));
    return builder;
}

} // namespace

TEST_CASE("Target.fallsThroughBlocksThatEmitNothing")
{
    // An if whose then-arm stores, in a loop: the arm jumps to the join past the block of the other edge,
    // whose moves resolved to none and which emits nothing. The arm falls through instead: no jump lands on
    // the instruction right after it.
    auto const decoded =
        decodedOf(oneFunctionOf({ 0x03, 0x40,                                     // loop
                                  0x02, 0x40,                                     //   block
                                  0x20, 0x00, 0x28, 0x02, 0x00, 0x41, 0x09, 0x4B, //     p > 9
                                  0x0D, 0x00,                                     //     br_if 0
                                  0x20, 0x00, 0x41, 0x01, 0x36, 0x02, 0x00,       //     store p 1
                                  0x0B,                                           //   end
                                  0x20, 0x00, 0x41, 0x01, 0x6B, 0x22, 0x00,       //   p = p - 1
                                  0x0D, 0x00,                                     //   br_if 0
                                  0x0B }));
    auto jumps = 0;
    for (auto const& [offset, instruction]: decoded)
        if (instruction.mnemonic == isoline::compiler::x86_64::Mnemonic::Jmp)
        {
            ++jumps;
            INFO("jmp at " << offset);
            CHECK(instruction.relative != 0);
        }
    CHECK(jumps > 0);
}

TEST_CASE("Target.loopsBranchBackThroughTheirLatch")
{
    // A counted loop: its back-edge's poll block, the latch, is laid out before the header and falls through
    // into it, and the loop's branch jumps back to it: the one backward jump is the conditional one, the
    // jumps to the module's labels (offset 0) aside, up to the return: the out-of-line paths after it jump
    // back to where they resume.
    auto const decoded = decodedOf(oneFunctionOf({ 0x03,
                                                   0x40, // loop
                                                   0x20,
                                                   0x00,
                                                   0x41,
                                                   0x01,
                                                   0x6B,
                                                   0x22,
                                                   0x00,
                                                   0x0D,
                                                   0x00, //   p--
                                                   0x0B }));
    auto backward = 0;
    for (auto const& entry: decoded)
    {
        if (entry.instruction.mnemonic == isoline::compiler::x86_64::Mnemonic::Ret)
            break;
        if (entry.instruction.relative >= 0 || entry.target() == 0)
            continue;
        INFO(isoline::compiler::x86_64::textOf(entry.instruction) << " at " << entry.offset);
        CHECK(entry.instruction.mnemonic == isoline::compiler::x86_64::Mnemonic::Jcc);
        ++backward;
    }
    CHECK(backward == 1);
}

TEST_CASE("Target.selectsThroughItsSelector")
{
    // The target's select() is its Selector over its own features and conventions.
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder.type(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                             .results = { isoline::binary::I32 } });
    builder.function(0, {}, isoline::binary::testing::localGet(0));
    auto const options = SelectionOptions {};
    auto const expected = selectOf(builder, options);
    auto const translated = isoline::compiler::translation::testing::translateOf(builder);
    auto const description = isoline::compiler::x86_64::testing::descriptionOf(options);
    auto const target = X64Target::create(description);
    REQUIRE(target.has_value());
    auto const config =
        isoline::compiler::CompileConfig { description, isoline::runtime::ExecutionMode::Production };
    auto const context = isoline::compiler::machine::SelectionContext {
        .config = config,
        .module = *translated->module,
        .codeIndex = 0,
        .importedFunctions = 0,
        .interruption = isoline::compiler::x86_64::testing::neverInterrupted,
        .memory = translated->memory
    };
    auto const selected = target->select(*translated->function, context);
    REQUIRE(selected.has_value());
    CHECK(isoline::compiler::x86_64::testing::namesOf(*selected)
          == isoline::compiler::x86_64::testing::namesOf(*expected->function));
}

TEST_CASE("Target.constraintTablesRebuildAtRuntime")
{
    // The constraint tables are built at compile time; built again at run time, they agree.
    namespace x64 = isoline::compiler::x86_64;
    for (auto const& row: x64::EncodingTable)
    {
        INFO(row.name);
        auto const rebuilt = x64::constraintsOf(row);
        auto const& built = x64::MnemonicConstraintTable[static_cast<std::size_t>(row.mnemonic)];
        CHECK(rebuilt.count == built.count);
        CHECK(std::ranges::equal(std::span { rebuilt.rows }.first(rebuilt.count),
                                 std::span { built.rows }.first(built.count)));
    }
    using Constraints = x64::PseudoConstraints<x64::SystemVConvention>;
    auto lead = std::array { x64::detail::NotRead, x64::detail::NotRead, x64::detail::NotRead };
    auto const direct = x64::detail::callRows<Constraints::DirectLayout.size()>(
        lead, x64::WasmInternalConvention, x64::detail::Positions::Each, x64::detail::Positions::Each);
    CHECK(std::ranges::equal(direct, Constraints::CallDirect));
    // Without argument or result positions, the same call's rows are its leading row and its clobber row.
    auto const bare = x64::detail::callRows<Constraints::DirectLayout.size()>(
        lead, x64::WasmInternalConvention, x64::detail::Positions::None, x64::detail::Positions::None);
    CHECK(bare[0] == lead[0]);
    CHECK(bare[1] == lead[1]);
    CHECK(bare[2] == lead[2]);
    CHECK(bare[3].role == isoline::compiler::machine::OperandRole::Clobber);
    CHECK(std::ranges::all_of(std::span { bare }.subspan(4), [](auto const& row) {
        return row == isoline::compiler::machine::OperandConstraint {};
    }));
    auto const leadCount = lead.size();
    CHECK(Constraints::wasmCall(leadCount).size() == Constraints::DirectLayout.size());
    CHECK(x64::detail::general(isoline::compiler::machine::OperandRole::Use).registerClass
          == RegisterClass::General);
}

TEST_CASE("Target.copiesClampFromTheFunctionsZero")
{
    // memory.copy's inline range check clamps the count under the Spectre guard from the function's constant
    // 0, rip-relative, as every other clamp does: within one memory, one cmova, on the further end of the
    // two ranges, that reads past the code.
    auto const decoded = decodedOf(oneFunctionOf({ 0x20,
                                                   0x00, // p
                                                   0x41,
                                                   0x00, // 0
                                                   0x20,
                                                   0x00, // p
                                                   0xFC,
                                                   0x0A,
                                                   0x00,
                                                   0x00,     // memory.copy 0 0
                                                   0x01 })); // nop
    REQUIRE_FALSE(decoded.empty());
    auto const codeEnd = static_cast<int64_t>(decoded.back().offset + decoded.back().instruction.length);
    auto clamps = 0;
    for (auto const& entry: decoded)
    {
        auto const& instruction = entry.instruction;
        if (instruction.mnemonic != isoline::compiler::x86_64::Mnemonic::Cmovcc64RM)
            continue;
        auto const* condition =
            std::get_if<isoline::compiler::machine::Immediate>(instruction.operands.data());
        REQUIRE(condition != nullptr);
        INFO("cmov at " << entry.offset);
        CHECK(condition->value == static_cast<int64_t>(isoline::compiler::x86_64::ConditionCode::Above));
        CHECK(entry.target() >= codeEnd);
        ++clamps;
    }
    CHECK(clamps == 1);
}

TEST_CASE("Target.codeLimitIsARowPerTarget")
{
    // x86-64's call and jump forms take a rel32: a module's code spans at most 2 GiB − 1, under every ABI.
    // (arm64's 128 MiB row is checked with Arm64Target, P6 Task 9.)
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
    {
        auto const target =
            X64Target::create(TargetDescription { .architecture = Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        CHECK(target->codeLimit() == (uint64_t { 1 } << 31U) - 1);
    }
}

TEST_CASE("Target.hostAdapterCallsItsThunkThroughARegister")
{
    // A typed host function's thunk, called on every typed host call: through rax, loaded from the record,
    // never `call [r11 + thunk]`, which Zen 5 microcodes (six ops, about two cycles more). Under both host
    // conventions; the stubs of the adapter's slow paths are no typed call's.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const target =
            X64Target::create(TargetDescription { .architecture = Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto buffer = CodeBuffer { arena };
        auto const types = std::array { isoline::compiler::intermediate::Type::I32 };
        target->emitHostAdapter(types, types, buffer, buffer.createLabel());
        auto const texts = instructionsOf(buffer);
        auto const thunk = std::ranges::find(texts, std::string_view { "call rax" });
        REQUIRE(thunk != texts.end());
        REQUIRE(thunk != texts.begin());
        CHECK(std::prev(thunk)->starts_with("mov rax, qword ptr [r11"));
        // The first call is the thunk's: no call through memory before it.
        CHECK(std::ranges::none_of(texts.begin(), thunk, callsThroughMemory));
    }
}

TEST_CASE("Target.typedEntryReadsTheShadowStackPointerWhereTheStateAsks")
{
    // rdsspq, microcoded on Zen 5 even where shadow stacks are off, only where the execution state says the
    // process may run on one (compiler::ShadowStackSave::Read); the slot gets rax either way, 0 where
    // skipped. Once r15 holds the state, before the call into the function.
    static_assert(std::to_underlying(isoline::compiler::ShadowStackSave::Skipped) == 0);
    auto const offset =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::ShadowStackSave).offset;
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const target =
            X64Target::create(TargetDescription { .architecture = Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto buffer = CodeBuffer { arena };
        auto const type = isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                      .results = { isoline::binary::I32 } };
        REQUIRE(target->hasTypedEntry(type));
        auto const trapExit = buffer.createLabel();
        target->emitTypedEntry(type, buffer, trapExit);
        // The trap exit is the trampoline's, which this buffer lacks: its jumps land past the entry.
        buffer.bind(trapExit);
        auto const texts = instructionsOf(buffer);
        auto const compare = std::ranges::find(texts, std::format("cmp byte ptr [r15 + {}], 0", offset));
        REQUIRE(compare != texts.end());
        auto const index = static_cast<std::size_t>(compare - texts.begin());
        REQUIRE((index >= 3 && index + 3 < texts.size()));
        CHECK(texts[index - 3].starts_with("mov r15, qword ptr [r10"));
        CHECK(texts[index - 2].starts_with("mov r14, qword ptr [r10"));
        CHECK(texts[index - 1] == "xor eax, eax");
        CHECK(texts[index + 1].starts_with("je "));
        CHECK(texts[index + 2] == "rdsspq rax");
        CHECK(texts[index + 3] == "mov qword ptr [rsp], rax");
        // The one read: the frame no longer reads it before the state is known.
        CHECK(std::ranges::count(texts, std::string_view { "rdsspq rax" }) == 1);
        auto const call =
            std::ranges::find_if(texts, [](std::string const& text) { return text.starts_with("call "); });
        REQUIRE(call != texts.end());
        CHECK(compare < call);
    }
}
