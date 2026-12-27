// SPDX-License-Identifier: Apache-2.0
//
// isoline_wasi_run_command() (plan P17b Task 11): a wasi:cli/command's `run` on the WASI host's loop, and
// what it ended in.
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <random>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/c/detail/Wasi.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>

namespace
{

constexpr auto Second = uint64_t { 1'000'000'000 };

/// The whole of the file at @p path, read through the platform's file system rather than an iostream: GCC
/// 14's release build reports a potential null dereference inside std::istreambuf_iterator
/// (-Werror=null-dereference).
auto fileText(std::filesystem::path const& path) -> std::string
{
    auto text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    return std::move(*text);
}

/// The text of the test component @p name (tests/c/data/components/).
auto componentText(std::string_view name) -> std::string
{
    return fileText(std::filesystem::path { ISOLINE_C_TEST_COMPONENTS } / name);
}

/// The code of @p error, which is freed; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? isoline_error_code_t { 0 } : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// What standard output and standard error received, and what a write does beside.
struct Output
{
    std::string bytes;
    std::string errors;
    std::function<void()> onWrite;
};

void ISOLINE_CALL writeOutput(void* context,
                              isoline_stdio_stream_t stream,
                              uint8_t const* bytes,
                              size_t length)
{
    auto& output = *static_cast<Output*>(context);
    (stream == ISOLINE_STDIO_OUTPUT ? output.bytes : output.errors)
        .append(reinterpret_cast<char const*>(bytes), length);
    if (output.onWrite)
        output.onWrite();
}

/// A component in its binary form.
struct ComponentBinary
{
    std::vector<std::byte> bytes;
};

/// A component instantiated in a WASI store whose standard output and error are the rig's.
struct CommandRig
{
    /// A component of @p text, granted the defaults.
    explicit CommandRig(std::string const& text):
        CommandRig { ComponentBinary { isoline::component::runtime::testing::componentOfText(text) },
                     nullptr }
    {
    }

    /// The component @p binary, granted @p grants (NULL: the defaults).
    CommandRig(ComponentBinary const& binary, isoline_wasi_grants_t const* grants):
        engine { wasm_engine_new() }
    {
        REQUIRE(isoline_component_options_new(&features) == nullptr);
        for (auto const feature: { ISOLINE_COMPONENT_FEATURE_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_MAP,
                                   ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,
                                   ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
                                   ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT })
            REQUIRE(isoline_component_options_set_feature(features, feature, ISOLINE_FEATURE_ENABLED)
                    == nullptr);
        auto const& bytes = binary.bytes;
        auto* const loaded = isoline_component_new(
            engine, features, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component);
        INFO((loaded == nullptr ? std::string {} : std::string { isoline_error_message(loaded) }));
        REQUIRE(loaded == nullptr);
        auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
        REQUIRE(isoline_wasi_options_new(&options) == nullptr);
        for (auto const stream: { ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_ERROR })
            REQUIRE(isoline_wasi_options_set_stdio_mode(
                        options, static_cast<isoline_stdio_stream_t>(stream), ISOLINE_STDIO_CALLBACK)
                    == nullptr);
        REQUIRE(isoline_wasi_options_set_stdio_callbacks(options, nullptr, writeOutput, &output, nullptr)
                == nullptr);
        REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
        isoline_wasi_options_delete(options);
        REQUIRE(isoline_component_linker_new(features, &linker) == nullptr);
        REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
        REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, grants, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    }
    CommandRig(CommandRig const&) = delete;
    CommandRig(CommandRig&&) = delete;
    CommandRig& operator=(CommandRig const&) = delete;
    CommandRig& operator=(CommandRig&&) = delete;
    ~CommandRig()
    {
        wasm_trap_delete(trap);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_wasi_host_delete(host);
        isoline_component_delete(component);
        isoline_component_options_delete(features);
        wasm_engine_delete(engine);
    }

    /// Runs the command for at most @p timeout.
    auto run(uint64_t timeout = 10 * Second) -> isoline_command_outcome_t
    {
        auto outcome = isoline_command_outcome_t {};
        outcome.struct_size = sizeof outcome;
        REQUIRE(isoline_wasi_run_command(host, store, instance, timeout, &outcome, &trap) == nullptr);
        return outcome;
    }

    Output output;
    wasm_engine_t* engine;
    isoline_component_options_t* features = nullptr;
    isoline_component_t* component = nullptr;
    isoline_wasi_host_t* host = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    wasm_trap_t* trap = nullptr;
};

} // namespace

TEST_CASE("wasiCommand.helloPrints", "[c-api][wasi]")
{
    auto rig = CommandRig { componentText("command-hello.wat") };
    auto const outcome = rig.run();
    CHECK(outcome.end == ISOLINE_COMMAND_RETURNED);
    CHECK(outcome.exit_code == 0);
    CHECK(rig.trap == nullptr);
    CHECK(rig.output.bytes == "hello\n");
}

TEST_CASE("wasiCommand.errIsOne", "[c-api][wasi]")
{
    auto rig = CommandRig { componentText("command-err.wat") };
    auto const outcome = rig.run();
    CHECK(outcome.end == ISOLINE_COMMAND_RETURNED);
    CHECK(outcome.exit_code == 1);
}

TEST_CASE("wasiCommand.exitCodeFromExit", "[c-api][wasi]")
{
    auto rig = CommandRig { componentText("command-exit.wat") };
    auto const outcome = rig.run();
    CHECK(outcome.end == ISOLINE_COMMAND_EXIT_REQUESTED);
    CHECK(outcome.exit_code == 7);
    CHECK(rig.trap == nullptr);
}

TEST_CASE("wasiCommand.trapIs134", "[c-api][wasi]")
{
    auto rig = CommandRig { componentText("command-trap.wat") };
    auto const outcome = rig.run();
    CHECK(outcome.end == ISOLINE_COMMAND_TRAPPED);
    CHECK(outcome.exit_code == 134);
    REQUIRE(rig.trap != nullptr);
    CHECK(isoline_trap_failure(rig.trap) == ISOLINE_CALL_FAILURE_TRAP);
    CHECK(rig.output.bytes == "partial");
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
}

TEST_CASE("wasiCommand.notACommand", "[c-api][wasi]")
{
    auto rig = CommandRig { std::string { isoline::wasi::testing::CliGuest } };
    auto outcome = isoline_command_outcome_t {};
    outcome.struct_size = sizeof outcome;
    CHECK(codeOf(isoline_wasi_run_command(rig.host, rig.store, rig.instance, Second, &outcome, &rig.trap))
          == ISOLINE_ERROR_NOT_A_COMMAND);
}

TEST_CASE("wasiCommand.interruptEndsRun", "[c-api][wasi][threading]")
{
    auto rig = CommandRig { componentText("command-hello.wat") };
    auto* const handle = isoline_component_store_interrupt_handle(rig.store);
    rig.output.onWrite = [handle] {
        auto const interrupter =
            isoline::testing::JoiningThread { [handle] { isoline_interrupt_handle_interrupt(handle); } };
    };
    auto const outcome = rig.run();
    isoline_interrupt_handle_delete(handle);
    CHECK(outcome.end == ISOLINE_COMMAND_TRAPPED);
    CHECK(outcome.exit_code == 134);
    REQUIRE(rig.trap != nullptr);
    CHECK(isoline_trap_failure(rig.trap) == ISOLINE_CALL_FAILURE_INTERRUPTED);
}

TEST_CASE("wasiCommand.timedOut", "[c-api][wasi]")
{
    // A timeout of none: the guest runs until it waits for its output to be written, which takes a turn of
    // the host's loop.
    auto rig = CommandRig { componentText("command-hello.wat") };
    auto const outcome = rig.run(0);
    CHECK(outcome.end == ISOLINE_COMMAND_TIMED_OUT);
    CHECK(outcome.exit_code == 0);
    CHECK(rig.trap == nullptr);
}

TEST_CASE("wasiCommand.olderOutcomeStructGetsPrefix", "[c-api][wasi]")
{
    auto rig = CommandRig { componentText("command-exit.wat") };
    auto outcome = isoline_command_outcome_t {};
    std::memset(&outcome, 0xAA, sizeof outcome);
    outcome.struct_size = offsetof(isoline_command_outcome_t, exit_code); // a struct that ends before it
    REQUIRE(isoline_wasi_run_command(rig.host, rig.store, rig.instance, 10 * Second, &outcome, &rig.trap)
            == nullptr);
    CHECK(outcome.end == ISOLINE_COMMAND_EXIT_REQUESTED);
    CHECK(outcome.exit_code == 0xAA);

    auto tooSmall = isoline_command_outcome_t {};
    tooSmall.struct_size = sizeof(size_t);
    CHECK(codeOf(isoline_wasi_run_command(rig.host, rig.store, rig.instance, Second, &tooSmall, &rig.trap))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("wasiCommand.nullArgumentsRefused", "[c-api][wasi]")
{
    auto outcome = isoline_command_outcome_t {};
    outcome.struct_size = sizeof outcome;
    CHECK(codeOf(isoline_wasi_run_command(nullptr, nullptr, nullptr, 0, &outcome, nullptr))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
}

namespace
{

/// One wasi-testsuite command of the subset: its guest, and the arguments and environment its manifest gives.
struct SuiteRow
{
    std::string_view name;
    std::vector<std::string_view> arguments = {};
    std::vector<std::pair<std::string_view, std::string_view>> environment = {};
};

/// The subset (plan P17b Task 11): ten guests of the groups the C host serves (cli, clocks, random,
/// filesystem), each group's plain cases and the exits. The arguments and environment are their manifests'
/// (<name>.json beside the guest); the exit status and root directory are read from the manifest itself.
auto suiteRows() -> std::vector<SuiteRow>
{
    return {
        { .name = "cli-env",
          .arguments = { "a", "b", "42" },
          .environment = { { "foo", "bar" }, { "baz", "42" } } },
        { .name = "cli-exit" },
        { .name = "run-with-err" },
        { .name = "monotonic-clock" },
        { .name = "wall-clock" },
        { .name = "random" },
        { .name = "filesystem-dotdot" },
        { .name = "filesystem-open-errors" },
        { .name = "filesystem-read-directory" },
        { .name = "filesystem-stat" },
    };
}

/// What a wasi-testsuite manifest expects: its exit status (0 unless a `wait` names one) and its root
/// directory (none when it names none). No manifest is a run of no arguments that exits 0.
struct SuiteExpectation
{
    int exitCode = 0;
    std::string root;
};

auto expectationOf(std::filesystem::path const& manifest) -> SuiteExpectation
{
    auto expectation = SuiteExpectation {};
    if (!std::filesystem::exists(manifest))
        return expectation;
    auto const text = fileText(manifest);
    auto match = std::smatch {};
    if (std::regex_search(text, match, std::regex { R"re("exit_code"\s*:\s*([0-9]+))re" }))
        expectation.exitCode = std::stoi(match[1].str());
    if (std::regex_search(text, match, std::regex { R"re("root"\s*:\s*"([^"]+)")re" }))
        expectation.root = match[1].str();
    return expectation;
}

} // namespace

// Ten of the pinned wasi-testsuite's commands, run through the C API alone as `isoline run` runs them
// (tests/wasi/isoline_adapter.py): the guest's file name as its first argument, the manifest's environment,
// and a fresh copy of its root directory granted read-write as `/`. Skipped until wasi-testsuite-fetch ran.
TEST_CASE("wasiCommand.testsuiteSubset", "[.][c-api][wasi][wasi-suite]")
{
    auto const suite = std::filesystem::path { ISOLINE_C_WASI_TESTSUITE } / "prebuilt";
    if (!std::filesystem::exists(suite))
        SKIP("wasi-testsuite not fetched (the target wasi-testsuite-fetch)");
    for (auto const& row: suiteRows())
    {
        auto const guest = suite / (std::string { row.name } + ".wasm");
        REQUIRE(std::filesystem::exists(guest));
        auto const expectation = expectationOf(suite / (std::string { row.name } + ".json"));
        INFO(row.name);

        auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
        REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
        auto const program = guest.filename().string();
        REQUIRE(isoline_wasi_grants_add_argument(grants, program.data(), program.size()) == nullptr);
        for (auto const argument: row.arguments)
            REQUIRE(isoline_wasi_grants_add_argument(grants, argument.data(), argument.size()) == nullptr);
        for (auto const& [name, value]: row.environment)
            REQUIRE(isoline_wasi_grants_add_environment(
                        grants, name.data(), name.size(), value.data(), value.size())
                    == nullptr);
        auto const root = std::filesystem::temp_directory_path()
                          / ("isoline-c-wasi-suite-" + std::to_string(std::random_device {}()));
        if (!expectation.root.empty())
        {
            std::filesystem::copy(suite / expectation.root, root, std::filesystem::copy_options::recursive);
            auto const host = root.string();
            REQUIRE(isoline_wasi_grants_add_directory(
                        grants, host.data(), host.size(), "/", 1, ISOLINE_DIRECTORY_READ_WRITE)
                    == nullptr);
        }
        {
            auto const text = fileText(guest);
            auto const bytes = std::as_bytes(std::span { text });
            auto rig = CommandRig { ComponentBinary { { bytes.begin(), bytes.end() } }, grants };
            auto const outcome = rig.run(60 * Second);
            INFO("stdout: " << rig.output.bytes);
            INFO("stderr: " << rig.output.errors);
            CHECK((outcome.end == ISOLINE_COMMAND_RETURNED || outcome.end == ISOLINE_COMMAND_EXIT_REQUESTED));
            CHECK(std::cmp_equal(outcome.exit_code, expectation.exitCode));
            CHECK(rig.trap == nullptr);
        }
        isoline_wasi_grants_delete(grants);
        auto error = std::error_code {};
        std::filesystem::remove_all(root, error);
    }
}

// Review finding 3: a command that ended without a status of its own exits 1, as `isoline run` does; a trap
// 134.
TEST_CASE("wasiCommand.endsWithoutStatusExitOne", "[c-api][wasi]")
{
    using isoline::wasi::CommandEnd;
    for (auto const end:
         { CommandEnd::HostFailure, CommandEnd::NoResult, CommandEnd::Stuck, CommandEnd::Stopped })
    {
        INFO(static_cast<int>(end));
        CHECK(isoline::c::detail::commandEndOutcome(end).exitCode == 1);
    }
    CHECK(isoline::c::detail::commandEndOutcome(CommandEnd::Trapped).exitCode == 134);
    CHECK(isoline::c::detail::commandEndOutcome(CommandEnd::Stuck).end == ISOLINE_COMMAND_STUCK);
}
