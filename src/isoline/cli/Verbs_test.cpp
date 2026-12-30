// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>
#include <core/async/SyncRun.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::FeatureSet;
using isoline::binary::canonicalize;
using isoline::binary::decodeModule;
using isoline::binary::encodeModule;
using isoline::binary::MemoryType;
using isoline::binary::Module;
using isoline::cli::compileVerb;
using isoline::cli::disassembleCoreModule;
using isoline::cli::disassembleVerb;
using isoline::cli::ExitCode;
using isoline::cli::exitCodeOf;
using isoline::cli::FeatureChoice;
using isoline::cli::loadFailure;
using isoline::cli::Refusal;
using isoline::cli::Refusals;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;
using isoline::cli::testing::MemoryFiles;
using isoline::text::compileText;
using isoline::text::CoreForms;
using isoline::text::TextLimits;

namespace
{

/// A wide-arithmetic module, which WebAssembly 3.0 does not have.
constexpr auto WideArithmetic =
    std::string_view { "(module (func (param i64 i64 i64 i64) (result i64 i64)"
                       " local.get 0 local.get 1 local.get 2 local.get 3 i64.add128))" };

/// The component preamble: the magic number, then version 0x0d and layer 1.
constexpr auto ComponentPreamble = std::string_view { "\0asm\x0d\0\x01\0", 8 };

/// A verb's world: in-memory files and the diagnostics it printed.
struct Harness
{
    MemoryFiles files;
    std::ostringstream printed;
    std::ostringstream diagnostics;
    isoline::cli::testing::ToolEnvironmentFixture tool {};
    FeatureChoice features = FeatureChoice::All;
    TextLimits limits {};

    /// The context the verbs run with.
    [[nodiscard]] VerbContext context()
    {
        return VerbContext { .files = files,
                             .output = printed,
                             .diagnostics = diagnostics,
                             .environment = tool.environment,
                             .features = features,
                             .limits = limits };
    }

    /// The arguments of a verb reading @p input and writing @p output.
    [[nodiscard]] static VerbArguments arguments(std::string_view input, std::string_view output)
    {
        auto arguments = VerbArguments { .input = std::string { input }, .options = {}, .trailing = {} };
        arguments.options[static_cast<std::size_t>(VerbOption::Output)] = std::string { output };
        return arguments;
    }

    [[nodiscard]] ExitCode compile(std::string_view input = "a.wat", std::string_view output = "a.wasm")
    {
        return core::async::syncRun(compileVerb(context(), arguments(input, output)));
    }

    [[nodiscard]] ExitCode disassemble(std::string_view input = "a.wasm", std::string_view output = "a.wat")
    {
        return core::async::syncRun(disassembleVerb(context(), arguments(input, output)));
    }
};

/// The bytes of @p source, which must compile.
std::vector<std::byte> compiled(std::string_view source)
{
    auto bytes = compileText(source, TextLimits {}, CoreForms);
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The module of @p bytes, which must decode with every feature.
Module decoded(std::vector<std::byte> const& bytes)
{
    auto module = decodeModule(bytes, FeatureSet::all());
    REQUIRE(module.has_value());
    return std::move(*module);
}

} // namespace

TEST_CASE("Verbs.compile")
{
    auto harness = Harness {};
    harness.files.add("a.wat", "(module (func (export \"f\")))");
    CHECK(harness.compile() == ExitCode::Success);
    CHECK(harness.diagnostics.str().empty());
    REQUIRE(harness.files.files.contains("a.wasm"));
    auto const module = decoded(harness.files.files.at("a.wasm"));
    REQUIRE(module.exports.size() == 1);
    CHECK(module.exports.front().name == "f");
}

TEST_CASE("Verbs.compileAcceptsWhatRunRuns")
{
    // A stackful async lift, which a wasi:cli/command's `run` may be: `isoline run` runs it, so `isoline
    // compile` takes it (componentFeaturesFor()).
    auto harness = Harness {};
    harness.files.add("a.wat", R"((component
  (core module $m (func (export "run")))
  (core instance $i (instantiate $m))
  (func (export "run") async (canon lift (core func $i "run") async))))");
    CHECK(harness.compile() == ExitCode::Success);
    CHECK(harness.diagnostics.str().empty());
    CHECK(harness.files.files.contains("a.wasm"));
}

TEST_CASE("Verbs.compileReportsValidationError")
{
    auto harness = Harness {};
    SECTION("within a body")
    {
        harness.files.add("a.wat", "(module\n  (func (i32.add)))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        auto const diagnostics = harness.diagnostics.str();
        INFO(diagnostics);
        CHECK(diagnostics.starts_with("a.wat: error: function 0, instruction 0: "));
        CHECK(diagnostics.contains("type mismatch"));
    }
    SECTION("at its function and instruction")
    {
        harness.files.add("a.wat", "(module (func) (func nop nop i32.add))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(
            harness.diagnostics.str().starts_with("a.wat: error: function 1, instruction 2: type mismatch"));
    }
    SECTION("in a function, outside its instructions")
    {
        // A local of a type the module does not have fails before the body's first instruction.
        harness.files.add("a.wat", "(module (func) (func (local (ref 5))))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat: error: function 1: unknown type 5\n");
    }
    SECTION("outside every body")
    {
        harness.files.add("a.wat", "(module (export \"f\" (func 0)))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat: error: unknown function 0\n");
    }
    CHECK_FALSE(harness.files.files.contains("a.wasm"));
}

TEST_CASE("Verbs.compileSyntaxError")
{
    auto harness = Harness {};
    harness.files.add("a.wat", "(module (fnc))");
    CHECK(harness.compile() == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str() == "a.wat:1:10: error: unknown operator fnc\n");
    CHECK_FALSE(harness.files.files.contains("a.wasm"));
}

TEST_CASE("Verbs.disassemble")
{
    auto harness = Harness {};
    auto const bytes = compiled("(module (func (export \"f\") (result i32) i32.const 42))");
    harness.files.files["a.wasm"] = bytes;
    CHECK(harness.disassemble() == ExitCode::Success);
    CHECK(harness.diagnostics.str().empty());
    auto const text = harness.files.text("a.wat");
    INFO(text);
    CHECK(text.contains("(export \"f\" (func 0))"));
    auto const canonical = canonicalize(bytes, FeatureSet::all());
    REQUIRE(canonical.has_value());
    CHECK(compiled(text) == *canonical);
}

TEST_CASE("Verbs.disassembleMalformed")
{
    auto harness = Harness {};
    // A module whose type section claims a type it does not have.
    harness.files.add("a.wasm", std::string_view { "\0asm\x01\0\0\0\x01\x01\x01", 11 });
    CHECK(harness.disassemble() == ExitCode::InputRefused);
    auto const diagnostics = harness.diagnostics.str();
    INFO(diagnostics);
    CHECK(diagnostics.starts_with("a.wasm: error at offset 0x"));
    CHECK_FALSE(harness.files.files.contains("a.wat"));
    // A binary shorter than any preamble is read as a core module, whose decoder says what is wrong.
    harness.diagnostics.str({});
    harness.files.add("b.wasm", std::string_view { "\0asm", 4 });
    CHECK(harness.disassemble("b.wasm", "b.wat") == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str().starts_with("b.wasm: error at offset 0x"));
}

TEST_CASE("Verbs.componentCompileAndDisassemble")
{
    auto harness = Harness {};
    SECTION("the empty component is its preamble, both ways")
    {
        harness.files.add("a.wat", "(component)");
        CHECK(harness.compile() == ExitCode::Success);
        CHECK(harness.diagnostics.str().empty());
        REQUIRE(harness.files.files.contains("a.wasm"));
        CHECK(harness.files.text("a.wasm") == ComponentPreamble);
        harness.files.files.erase("a.wat");
        CHECK(harness.disassemble() == ExitCode::Success);
        CHECK(harness.files.text("a.wat") == "(component\n)\n");
    }
    SECTION("a component round-trips through its text")
    {
        harness.files.add(
            "a.wat",
            R"wat((component $c (core module $m (func $g (export "f"))) (core instance $i (instantiate $m))
                                 (type $t (func (result u32))) (alias core export $i "f" (core func $f))))wat");
        CHECK(harness.compile() == ExitCode::Success);
        auto const first = harness.files.files.at("a.wasm");
        CHECK(harness.disassemble("a.wasm", "b.wat") == ExitCode::Success);
        CHECK(harness.compile("b.wat", "b.wasm") == ExitCode::Success);
        CHECK(harness.files.files.at("b.wasm") == first);
        // The core module's own names are its raw name section.
        CHECK(harness.files.text("b.wat").contains(R"wat((@custom "name" (after code) "\00\02\01m)wat"));
    }
    SECTION("a component whose core module needs a feature the disassembly lacks")
    {
        // Wide arithmetic is a proposal past Wasm 3.0, so `--features wasm3` decodes no module using it.
        harness.files.add("a.wat", std::format("(component (core {})", WideArithmetic.substr(1)));
        CHECK(harness.compile() == ExitCode::Success);
        harness.features = FeatureChoice::Wasm3;
        CHECK(harness.disassemble("a.wasm", "b.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm: error: core module 0 at offset 0x"));
        CHECK_FALSE(harness.files.files.contains("b.wat"));
    }
    SECTION("a component that does not validate")
    {
        harness.files.add("a.wat", "(component (export \"f\" (func 0)))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wat: error: "));
        CHECK_FALSE(harness.files.files.contains("a.wasm"));
    }
    SECTION("a component whose core module does not validate")
    {
        harness.files.add("a.wat", "(component (core module (func (result i32))))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        // The core validator's own message, as wasm-tools reports an embedded module's error.
        CHECK(harness.diagnostics.str().starts_with("a.wat: error: type mismatch"));
    }
    SECTION("a component that does not decode")
    {
        // A binary form is its bytes: a section of the unknown id 0x7f passes compileText, not the decoder.
        harness.files.add("a.wat", R"wat((component binary "\00asm\0d\00\01\00" "\7f\00"))wat");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wat: error: "));
        CHECK(harness.diagnostics.str() == "a.wat: error: malformed section id: 127\n");
        CHECK_FALSE(harness.files.files.contains("a.wasm"));
    }
    SECTION("component text that is malformed")
    {
        harness.files.add("a.wat", "(component (type (list)))");
        CHECK(harness.compile() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat:1:23: error: unexpected token\n");
    }
    SECTION("a component binary that is malformed")
    {
        auto bytes = std::string { ComponentPreamble };
        bytes += std::string_view { "\x07\x05", 2 };
        harness.files.add("a.wasm", bytes);
        CHECK(harness.disassemble() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm: error at offset 0x"));
        CHECK_FALSE(harness.files.files.contains("a.wat"));
    }
    SECTION("a component whose core module does not decode")
    {
        auto bytes = std::string { ComponentPreamble };
        // A core module section of a module whose first section has the unknown id 0x7f.
        bytes += std::string_view { "\x01\x0a\x00"
                                    "asm\x01\x00\x00\x00\x7f\x00",
                                    12 };
        harness.files.add("a.wasm", bytes);
        CHECK(harness.disassemble() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm: error: core module 0 at offset 0x8: "));
    }
    SECTION("a component whose text would be too large")
    {
        harness.files.add("a.wat", "(component (type u8))");
        CHECK(harness.compile() == ExitCode::Success);
        harness.limits.maxSourceBytes = 8;
        CHECK(harness.disassemble("a.wasm", "b.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == "a.wasm: error: its text would be larger than the limit of 8 bytes\n");
    }
}

TEST_CASE("Verbs.featuresGate")
{
    auto harness = Harness {};
    SECTION("compile")
    {
        harness.files.add("a.wat", WideArithmetic);
        CHECK(harness.compile() == ExitCode::Success);
        harness.files.files.erase("a.wasm");
        harness.features = FeatureChoice::Wasm3;
        CHECK(harness.compile() == ExitCode::InputRefused);
        auto const diagnostics = harness.diagnostics.str();
        INFO(diagnostics);
        CHECK(diagnostics.starts_with("a.wat: error: "));
        CHECK(diagnostics.contains("wide-arithmetic"));
        CHECK_FALSE(harness.files.files.contains("a.wasm"));
    }
    SECTION("disassemble")
    {
        harness.files.files["a.wasm"] = compiled(WideArithmetic);
        CHECK(harness.disassemble() == ExitCode::Success);
        harness.files.files.erase("a.wat");
        harness.features = FeatureChoice::Wasm3;
        CHECK(harness.disassemble() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm: error at offset 0x"));
        CHECK_FALSE(harness.files.files.contains("a.wat"));
    }
}

TEST_CASE("Verbs.ioFailure")
{
    auto harness = Harness {};
    SECTION("an input that cannot be read")
    {
        harness.files.add("a.wat", "(module)");
        harness.files.unreadable.insert("a.wat");
        CHECK(harness.compile() == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str() == "a.wat: error: cannot read: Permission denied\n");
    }
    SECTION("an output that cannot be written")
    {
        harness.files.add("a.wat", "(module)");
        harness.files.unwritable.insert("a.wasm");
        CHECK(harness.compile() == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str() == "a.wasm: error: cannot write: Permission denied\n");
        harness.files.files["b.wasm"] = compiled("(module)");
        harness.files.unwritable.insert("a.wat");
        CHECK(harness.disassemble("b.wasm", "a.wat") == ExitCode::ToolFailure);
    }
    SECTION("the host out of memory")
    {
        harness.files.exhausting.insert("a.wat");
        CHECK(harness.compile() == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str() == "a.wat: error: out of memory\n");
    }
}

TEST_CASE("Verbs.missingInputIs127")
{
    auto harness = Harness {};
    CHECK(harness.compile("no-such.wat") == ExitCode::InputNotFound);
    CHECK(static_cast<int>(ExitCode::InputNotFound) == 127);
    CHECK(harness.diagnostics.str() == "no-such.wat: error: cannot read: No such file or directory\n");
    CHECK(harness.disassemble("no-such.wasm") == ExitCode::InputNotFound);
    CHECK_FALSE(harness.files.files.contains("a.wasm"));
    CHECK_FALSE(harness.files.files.contains("a.wat"));
}

TEST_CASE("Verbs.inputTooLarge")
{
    auto harness = Harness {};
    SECTION("compile: a text past maxSourceBytes")
    {
        harness.limits.maxSourceBytes = 8;
        harness.files.add("a.wat", "(module)");
        CHECK(harness.compile() == ExitCode::Success);
        harness.files.add("a.wat", "(module) ");
        CHECK(harness.compile("a.wat", "b.wasm") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat: error: larger than the limit of 8 bytes\n");
        CHECK_FALSE(harness.files.files.contains("b.wasm"));
    }
    SECTION("disassemble: a binary past maxModuleBytes")
    {
        harness.limits.maxModuleBytes = 8;
        // The empty module is the 8 bytes of its preamble.
        harness.files.files["a.wasm"] = compiled("(module)");
        CHECK(harness.disassemble() == ExitCode::Success);
        harness.files.files["a.wasm"].push_back(std::byte { 0 });
        CHECK(harness.disassemble("a.wasm", "b.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wasm: error: larger than the limit of 8 bytes\n");
        CHECK_FALSE(harness.files.files.contains("b.wat"));
    }
}

TEST_CASE("Verbs.writerRefusals")
{
    auto harness = Harness {};
    SECTION("text too large")
    {
        harness.files.files["a.wasm"] = compiled("(module (func (export \"a long export name\")))");
        harness.limits.maxSourceBytes = 32;
        CHECK(harness.disassemble() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == "a.wasm: error: its text would be larger than the limit of 32 bytes\n");
        auto const refused =
            disassembleCoreModule(harness.files.files.at("a.wasm"), harness.context(), "a.wasm");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().refusal == Refusal::TextTooLarge);
    }
    SECTION("a page size the text format cannot say")
    {
        auto module = Module {};
        module.memories.push_back(MemoryType { .limits = {}, .pageSizeLog2 = 32 });
        harness.files.files["a.wasm"] = encodeModule(module);
        CHECK(harness.disassemble() == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == "a.wasm: error: memory page size 2^32 or more cannot be written as text\n");
        auto const refused =
            disassembleCoreModule(harness.files.files.at("a.wasm"), harness.context(), "a.wasm");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().refusal == Refusal::PageSizeNotWritable);
    }
    CHECK_FALSE(harness.files.files.contains("a.wat"));
}

TEST_CASE("Verbs.refusalExitCodes")
{
    CHECK(exitCodeOf(Refusal::CommandLine) == ExitCode::ToolFailure);
    CHECK(exitCodeOf(Refusal::Unreadable) == ExitCode::ToolFailure);
    CHECK(exitCodeOf(Refusal::TextMalformed) == ExitCode::InputRefused);
    CHECK(exitCodeOf(Refusal::OutOfMemory) == ExitCode::ToolFailure);
    CHECK(exitCodeOf(Refusal::InternalError) == ExitCode::ToolFailure);
    for (auto const& row: Refusals)
    {
        CHECK(row.exitCode != ExitCode::Success);
        CHECK_FALSE(row.meaning.empty());
    }
}

TEST_CASE("Verbs.exitCodeRowsAreComplete")
{
    // D15, P14a D10: the tool's own failures in the band 125 to 127, a trap 134 on every OS, and Success;
    // nothing else, so 1 to 124 are a component's own exit status.
    auto reached = std::set<int> { static_cast<int>(ExitCode::Success) };
    for (auto const& row: Refusals)
        reached.insert(static_cast<int>(row.exitCode));
    CHECK(reached == std::set<int> { 0, 125, 126, 127, 134 });
    for (auto const& row: Refusals)
    {
        auto const code = static_cast<int>(row.exitCode);
        INFO(row.meaning);
        CHECK(((code >= 125 && code <= 127) || row.refusal == Refusal::Trapped));
    }
    CHECK(static_cast<int>(ExitCode::Trapped) == 134);
    CHECK(static_cast<int>(ExitCode::ToolFailure) == 125);
    CHECK(static_cast<int>(ExitCode::InputRefused) == 126);
    CHECK(exitCodeOf(Refusal::InputNotFound) == ExitCode::InputNotFound);
    CHECK(exitCodeOf(Refusal::Trapped) == ExitCode::Trapped);
    CHECK(exitCodeOf(Refusal::NotACommand) == ExitCode::InputRefused);
    CHECK(exitCodeOf(Refusal::GrantRefused) == ExitCode::ToolFailure);
    CHECK(exitCodeOf(Refusal::HostFailure) == ExitCode::ToolFailure);
}

TEST_CASE("Verbs.outputChecks")
{
    auto harness = Harness {};
    harness.files.add("a.wat", "(module)");
    SECTION("an output that names the input is refused before the input is read")
    {
        harness.files.exhausting.insert("a.wat");
        CHECK(harness.compile("a.wat", "a.wat") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str()
              == "a.wat: error: the output names the input, which it would overwrite\n");
        harness.files.files["a.wasm"] = compiled("(module)");
        CHECK(harness.disassemble("a.wasm", "a.wasm") == ExitCode::ToolFailure);
        CHECK(harness.files.files.at("a.wasm") == compiled("(module)"));
    }
    SECTION("a binary is not written to a terminal; text is")
    {
        harness.files.terminals.insert("-");
        CHECK(harness.compile("a.wat", "-") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str().starts_with("-: error: a binary is not written to a terminal"));
        CHECK_FALSE(harness.files.files.contains("-"));
        harness.files.files["a.wasm"] = compiled("(module)");
        CHECK(harness.disassemble("a.wasm", "-") == ExitCode::Success);
        CHECK(harness.files.text("-").starts_with("(module"));
    }
}

TEST_CASE("Verbs.loadFailure")
{
    auto const tooLarge = loadFailure(isoline::api::ModuleTooLarge { .bytes = 9, .limit = 8 }, "a.wat");
    CHECK(tooLarge.refusal == Refusal::InputTooLarge);
    CHECK(tooLarge.message == "a.wat: error: its module of 9 bytes is larger than the limit of 8 bytes");
    auto const exhausted = loadFailure(isoline::api::HostMemoryExhausted {}, "a.wat");
    CHECK(exhausted.refusal == Refusal::OutOfMemory);
    CHECK(exhausted.message == "a.wat: error: out of memory");
    auto const uncompiled = loadFailure(
        isoline::api::CompileLimitExceeded { .codeIndex = 3, .requested = 200, .limit = 128 }, "a.wat");
    CHECK(uncompiled.refusal == Refusal::InputTooLarge);
    CHECK(uncompiled.message
          == "a.wat: error: lowering function 3 needs 200 bytes, past the compile budget of 128 bytes");
    auto const tooManySlots =
        loadFailure(isoline::api::CompileLimitExceeded { .codeIndex = isoline::api::ModuleLevel,
                                                         .requested = 5'000'000'000,
                                                         .limit = 4'294'967'295,
                                                         .kind = isoline::api::CompileLimit::FrameSlots },
                    "a.wat");
    CHECK(
        tooManySlots.message
        == "a.wat: error: lowering the module-level records needs 5000000000 slots, past the frame slots of "
           "4294967295 slots");
    // The compiled engine's refusals: the verbs load with the reference engine, an embedder's may not.
    auto const deferred = loadFailure(isoline::api::CompileRefused { isoline::compiler::CompileError {
                                          .code = isoline::compiler::CompileErrorCode::UnsupportedFeature,
                                          .feature = isoline::Feature::Simd,
                                          .function = 2 } },
                                      "a.wat");
    CHECK(deferred.refusal == Refusal::EngineRefused);
    CHECK(deferred.message
          == "a.wat: error: the compiler refused it: feature not supported by the compiler: simd in function "
             "2");
    auto const unavailable = loadFailure(
        isoline::api::EngineUnavailable { .reason =
                                              isoline::api::EngineUnavailableReason::MissingCpuFeatures },
        "a.wat");
    CHECK(unavailable.refusal == Refusal::EngineRefused);
    CHECK(unavailable.message
          == "a.wat: error: the engine cannot run here: the CPU lacks a feature the engine was given");
    auto const precompiled = loadFailure(
        isoline::api::PrecompiledRefused { .reason = isoline::api::PrecompiledRefusal::WrongBuild }, "a.wat");
    CHECK(precompiled.refusal == Refusal::EngineRefused);
    CHECK(precompiled.message
          == std::format("a.wat: error: {}",
                         isoline::api::describe(isoline::api::LoadError { isoline::api::PrecompiledRefused {
                             .reason = isoline::api::PrecompiledRefusal::WrongBuild } })));
    auto const misfit = loadFailure(isoline::api::ContextSlotImportsRefused {}, "a.wat");
    CHECK(misfit.refusal == Refusal::InternalError);
    CHECK(misfit.message
          == "a.wat: error: internal error: the context slot imports it was given with do not fit it");
}

TEST_CASE("Verbs.documentationListsEveryRefusal")
{
    // docs/cli.md's exit status table (the cli-exit-codes block) is Refusals, row for row.
    auto const text =
        core::readFileAsString(std::filesystem::path { ISOLINE_SOURCE_DIR } / "docs" / "cli.md");
    REQUIRE_FALSE(text.empty());
    auto table =
        std::format("| Status | Refusal |\n| --- | --- |\n| 0 | {} |\n", isoline::cli::SuccessMeaning);
    for (auto const& row: Refusals)
        table += std::format("| {} | {} |\n", static_cast<int>(row.exitCode), row.meaning);
    CHECK(text.contains("<!-- cli-exit-codes:begin -->\n" + table + "<!-- cli-exit-codes:end -->\n"));
}

TEST_CASE("Verbs.threadsInstructionsCompile")
{
    // The CLI's default feature set is all(), which decodes threads instructions, and the verbs load with the
    // reference engine, which runs them: text that uses them compiles, and a binary that holds them is
    // disassembled.
    auto harness = Harness {};
    harness.files.add("a.wat",
                      "(module (memory 1)\n  (func atomic.fence)\n"
                      "  (func (result i32) (i32.atomic.load (i32.const 0))))");
    CHECK(harness.compile() == ExitCode::Success);
    INFO(harness.diagnostics.str());
    CHECK(harness.files.files.contains("a.wasm"));

    harness.diagnostics.str({});
    // (func atomic.fence) and (func (result i32) (i32.atomic.load (i32.const 0))), encoded by hand.
    harness.files.add("b.wasm",
                      std::string_view { "\0asm\x01\0\0\0"
                                         "\x01\x08\x02\x60\0\0\x60\0\x01\x7F"
                                         "\x03\x03\x02\0\x01"
                                         "\x05\x03\x01\0\x01"
                                         "\x0A\x10\x02\x05\0\xFE\x03\0\x0B\x08\0\x41\0\xFE\x10\x02\0\x0B",
                                         46 });
    CHECK(harness.disassemble("b.wasm", "b.wat") == ExitCode::Success);
    INFO(harness.diagnostics.str());
    auto const text = harness.files.text("b.wat");
    INFO(text);
    CHECK(text.contains("atomic.fence"));
    CHECK(text.contains("i32.atomic.load"));
    CHECK_FALSE(text.contains("align="));
}

TEST_CASE("Verbs.sharedMemoryCompiles")
{
    // A shared memory compiles, as the reference engine the verbs load with runs it, and a binary holding
    // (memory 1 1 shared) is disassembled as one; one without a maximum is invalid.
    auto harness = Harness {};
    harness.files.add("a.wat", "(module (memory 1 1 shared))");
    CHECK(harness.compile() == ExitCode::Success);
    INFO(harness.diagnostics.str());
    CHECK(harness.files.files.contains("a.wasm"));

    harness.diagnostics.str({});
    harness.files.add("c.wat", "(module (memory 1 shared))");
    CHECK(harness.compile("c.wat", "c.wasm") == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str().contains("shared memory must have maximum"));

    harness.diagnostics.str({});
    harness.files.add("b.wasm", std::string_view { "\0asm\x01\0\0\0\x05\x04\x01\x03\x01\x01", 14 });
    CHECK(harness.disassemble("b.wasm", "b.wat") == ExitCode::Success);
    INFO(harness.diagnostics.str());
    CHECK(harness.files.text("b.wat").contains("(memory 1 1 shared)"));
}
