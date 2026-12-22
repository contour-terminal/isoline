// SPDX-License-Identifier: Apache-2.0
//
// isoline_wasi_run_command() (plan P17b Task 11): a wasi:cli/command's `run` on the WASI host's loop, and
// what it ended in.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>

namespace
{

constexpr auto Second = uint64_t { 1'000'000'000 };

/// The text of the test component @p name (tests/c/data/components/).
auto componentText(std::string_view name) -> std::string
{
    auto file = std::ifstream { std::filesystem::path { ISOLINE_C_TEST_COMPONENTS } / name };
    REQUIRE(file.good());
    return std::string { std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {} };
}

/// The code of @p error, which is freed; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? isoline_error_code_t { 0 } : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// What standard output received, and what a write does beside.
struct Output
{
    std::string bytes;
    std::function<void()> onWrite;
};

void ISOLINE_CALL writeOutput(void* context,
                              isoline_stdio_stream_t stream,
                              uint8_t const* bytes,
                              size_t length)
{
    auto& output = *static_cast<Output*>(context);
    if (stream == ISOLINE_STDIO_OUTPUT)
        output.bytes.append(reinterpret_cast<char const*>(bytes), length);
    if (output.onWrite)
        output.onWrite();
}

/// A component of @p text instantiated in a WASI store whose standard output is the rig's.
struct CommandRig
{
    explicit CommandRig(std::string const& text): engine { wasm_engine_new() }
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
        auto const bytes = isoline::component::runtime::testing::componentOfText(text);
        REQUIRE(
            isoline_component_new(
                engine, features, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
            == nullptr);
        auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
        REQUIRE(isoline_wasi_options_new(&options) == nullptr);
        REQUIRE(isoline_wasi_options_set_stdio_mode(options, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_CALLBACK)
                == nullptr);
        REQUIRE(isoline_wasi_options_set_stdio_callbacks(options, nullptr, writeOutput, &output, nullptr)
                == nullptr);
        REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
        isoline_wasi_options_delete(options);
        REQUIRE(isoline_component_linker_new(features, &linker) == nullptr);
        REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
        REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, nullptr, &store) == nullptr);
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
