// SPDX-License-Identifier: Apache-2.0
//
// The hello example: a host embedding Isoline through its public API alone. It compiles a WebAssembly text
// module (hello.wat by default) to a binary, loads it with the best engine this host has (or the one --engine
// names), defines the guest's import env.log as a host function, then calls the guest's greet() and fib().
//
// Usage: hello [--engine reference|interpreter|compiled] [module.wat]

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

#ifndef ISOLINE_EXAMPLE_HELLO_WAT
    #error "ISOLINE_EXAMPLE_HELLO_WAT must name the default guest, hello.wat (examples/hello/CMakeLists.txt)"
#endif

namespace
{

namespace api = isoline::api;

/// What the command line asks the program to do.
enum class Action : uint8_t
{
    Run,  ///< Run the guest.
    Help, ///< Print the usage, and nothing else.
};

/// What the command line asks for.
struct Options
{
    Action action = Action::Run;                        ///< What to do.
    std::optional<api::ExecutionEngine> engine;         ///< The engine --engine names; none to pick the best.
    std::string modulePath = ISOLINE_EXAMPLE_HELLO_WAT; ///< The text module to run.
};

/// The engine the example runs the guest with, and why that one.
struct EngineChoice
{
    api::ExecutionEngine engine; ///< The engine.
    std::string reason;          ///< Why it was chosen, for the user.
};

/// The code env.log fails with when the guest names bytes outside its memory (HostFailure::code).
constexpr auto LogOutOfBounds = uint32_t { 1 };

/// The usage line.
constexpr auto Usage =
    std::string_view { "usage: hello [--engine reference|interpreter|compiled] [module.wat]" };

/// Visits a variant with one lambda per alternative: a missing one does not compile.
template <typename... Lambdas>
struct Overloaded: Lambdas...
{
    using Lambdas::operator()...;
};

/// Reads the command line.
/// @param args The arguments, the program's name excluded.
/// @return The options, or why the command line is wrong.
std::expected<Options, std::string> parseOptions(std::span<char* const> args)
{
    auto options = Options {};
    auto positional = std::optional<std::string> {};
    auto awaitingEngine = false;
    for (std::string_view const arg: args)
    {
        if (awaitingEngine)
        {
            // The API names the engines, so a new engine needs no edit here.
            auto const engine = api::parseExecutionEngine(arg);
            if (!engine)
                return std::unexpected { std::format("unknown engine '{}'", arg) };
            options.engine = *engine;
            awaitingEngine = false;
        }
        else if (arg == "--engine")
            awaitingEngine = true;
        else if (arg == "--help" || arg == "-h")
            options.action = Action::Help;
        else if (arg.starts_with('-') || positional.has_value())
            return std::unexpected { std::format("unexpected argument '{}'", arg) };
        else
            positional = std::string { arg };
    }
    if (awaitingEngine)
        return std::unexpected { std::string { "--engine needs a value" } };
    if (positional)
        options.modulePath = *positional;
    return options;
}

/// The configuration of an engine of kind @p engine: the compiled engine needs the CPU features its code may
/// use, named by the embedder (here: the running CPU's own), and compiles a subset of the language.
/// @param engine The engine.
/// @return Its configuration.
api::EngineConfig configFor(api::ExecutionEngine engine)
{
    if (engine == api::ExecutionEngine::Compiled)
        return api::EngineConfig { .features = api::compiledFeatures(),
                                   .engine = engine,
                                   .cpuFeatures = api::HostCpuFeatureProbe {}.features() };
    return api::EngineConfig { .engine = engine };
}

/// The best engine this host has, as the API chooses it: the compiled one where it has a backend, else the
/// fast interpreter.
/// @return The engine, and why.
EngineChoice bestEngine()
{
    auto const best = api::bestExecutionEngine();
    if (!best.compiledUnavailable)
        return { .engine = best.engine, .reason = "this host has a compiled backend" };
    return { .engine = best.engine,
             .reason = std::format("no compiled engine: {}",
                                   api::engineUnavailableRow(*best.compiledUnavailable).text) };
}

/// How a message names an entity of @p kind.
/// @param kind The kind.
/// @return Its name: "memory", say.
std::string_view nameOf(api::ExternKind kind)
{
    switch (kind)
    {
        case api::ExternKind::Func: return "function";
        case api::ExternKind::Table: return "table";
        case api::ExternKind::Memory: return "memory";
        case api::ExternKind::Global: return "global";
        case api::ExternKind::Tag: return "tag";
    }
    return "entity";
}

/// Why a call into the guest failed, in words.
/// @param error The call error.
/// @return Its description.
std::string describe(api::CallError const& error)
{
    return std::visit(
        Overloaded {
            [](api::Trap const& trap) { return std::format("the guest trapped: {}", specMessage(trap)); },
            [](api::HostFailure const& failure) -> std::string {
                switch (failure.kind)
                {
                    case api::HostFailureKind::Embedder:
                        if (failure.code == LogOutOfBounds)
                            return "env.log was given bytes outside the guest's memory";
                        return std::format("a host function failed (code {})", failure.code);
                    case api::HostFailureKind::ResultMismatch:
                        return "a host function's results are not of its type";
                    case api::HostFailureKind::ArgumentMismatch:
                        return "a host function passed values not of their types";
                    case api::HostFailureKind::LeafReentry:
                        return "a host function called back into its store, which its kind does not allow";
                }
                return "a host function failed";
            },
            [](api::UncaughtException const& thrown) {
                return std::format("the guest threw an exception nothing caught (tag {})", thrown.tag);
            },
            [](api::ValueMismatch const&) {
                return std::string { "the arguments or results do not fit the function's type" };
            },
            [](api::ForeignHandle const&) { return std::string { "the function belongs to another store" }; },
            [](api::StoreDeleted const&) { return std::string { "the function's store is gone" }; },
        },
        error.detail);
}

/// Why an export cannot be called as the C++ function asked for, in words.
/// @param error The typed call's error.
/// @return Its description.
std::string_view describe(api::TypedCallError const& error)
{
    switch (error.failure)
    {
        case api::TypedCallFailure::NotExported: return "the guest exports no function of that name";
        case api::TypedCallFailure::ForeignHandle: return "the function belongs to another store";
        case api::TypedCallFailure::StoreDeleted: return "the function's store is gone";
        case api::TypedCallFailure::SignatureMismatch: return "the guest's function has another signature";
    }
    return "the function cannot be called";
}

/// Why a module did not instantiate, in words.
/// @param error The instantiation error.
/// @return Its description.
std::string describe(api::InstantiateError const& error)
{
    return std::visit(
        Overloaded {
            [](api::EngineMismatch const&) {
                return std::string { "the module was loaded by an engine other than the store's" };
            },
            [](api::ImportCountMismatch const& mismatch) {
                return std::format(
                    "the module has {} imports, but {} were given", mismatch.expected, mismatch.given);
            },
            [](api::ForeignImport const& foreign) {
                return std::format("import {} is an entity of another store", foreign.index);
            },
            [](api::LinkError const& link) {
                return std::format("cannot link import {}: {}", link.importIndex, specMessage(link.code));
            },
            [](api::LimitExceeded const& exceeded) {
                return std::format("the store's {}", api::describe(exceeded));
            },
            [](api::AllocationFailure const& failure) {
                return std::format(
                    "its {} cannot be allocated: {}", nameOf(failure.kind), api::describe(failure.reason));
            },
            [](api::HostMemoryExhausted const&) {
                return std::string { "the host ran out of memory instantiating it" };
            },
            [](api::CallError const& call) {
                return std::format("its start function failed: {}", describe(call));
            },
            [](api::ObserverPollsMissing const&) {
                return std::string { "its code lacks the poll sites the store's poll observer needs" };
            },
            [](api::NativeGrantBelowRequired const& grant) {
                return std::format(
                    "it needs a native stack grant of {} bytes, not {}", grant.required, grant.granted);
            },
        },
        error);
}

/// Why a store could not be made, in words.
/// @param error The store error.
/// @return Its description.
std::string describe(api::StoreError error)
{
    switch (error)
    {
        case api::StoreError::NativeStackTooSmall:
            return "this thread's stack is too small for the store's limits";
        case api::StoreError::StackBoundsUnavailable:
            return "the system does not report where this thread's stack ends";
        case api::StoreError::NoBackendForHost: return "the compiled engine has no backend for this host";
        case api::StoreError::HostMemory:
            return "the host refused the address space of the store's dispatch rows";
        case api::StoreError::DebugCodeMissing: return "a debugger needs an engine of debug code";
        case api::StoreError::DebuggerWithObserver:
            return "a store has a debugger or a poll observer, not both";
        case api::StoreError::DebuggerInUse: return "the debugger is attached to another store";
    }
    return "the store was refused";
}

/// The text of the file at @p path.
/// @param path The file.
/// @return Its contents, or why it cannot be read.
std::expected<std::string, std::string> readFile(std::string const& path)
{
    auto status = std::error_code {};
    if (!std::filesystem::exists(path, status))
        return std::unexpected { std::format(
            "cannot open '{}': {}", path, status ? status.message() : std::string { "no such file" }) };
    if (!std::filesystem::is_regular_file(path, status))
        return std::unexpected { std::format("cannot read '{}': it is not a regular file", path) };
    auto const size = std::filesystem::file_size(path, status);
    if (status)
        return std::unexpected { std::format("cannot read '{}': {}", path, status.message()) };
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::unexpected { std::format("cannot open '{}' for reading", path) };
    auto text = std::string(size, '\0');
    if (!file.read(text.data(), static_cast<std::streamsize>(size)))
        return std::unexpected { std::format("cannot read '{}'", path) };
    return text;
}

/// The guest's env.log: prints the bytes [ptr, ptr + len) of the calling instance's memory as one line.
/// @param context The call's context, through which the guest's memory is read.
/// @param pointer Where the bytes start.
/// @param length How many there are.
/// @return Nothing; a host failure (LogOutOfBounds) when the range is outside the memory.
std::expected<void, api::Abrupt> hostLog(api::HostContext& context,
                                         uint32_t pointer,
                                         uint32_t length) noexcept
{
    auto const memory = context.callerMemory(0);
    if (!memory || uint64_t { pointer } + length > memory->size())
        return std::unexpected { api::Abrupt { api::HostFailure {
            .kind = api::HostFailureKind::Embedder, .code = LogOutOfBounds, .mismatch = std::nullopt } } };
    auto line = std::string {};
    for (auto const byte: memory->subspan(pointer, length))
        line.push_back(static_cast<char>(byte));
    std::cout << line << '\n';
    return {};
}

/// Compiles, loads and instantiates the guest, then calls greet() and fib().
/// @param options The command line.
/// @return Nothing, or what failed.
std::expected<void, std::string> run(Options const& options)
{
    // 1. The text module, compiled to a binary module through Isoline's text API.
    auto const source = readFile(options.modulePath);
    if (!source)
        return std::unexpected { source.error() };
    auto const bytes = isoline::text::compileText(*source, isoline::text::TextLimits {});
    if (!bytes)
        return std::unexpected { std::format("{}:{}:{}: {}",
                                             options.modulePath,
                                             bytes.error().position.line,
                                             bytes.error().position.column,
                                             isoline::text::specMessage(bytes.error())) };

    // 2. The engine: the one asked for, else the best this host has.
    auto const choice = options.engine
                            ? EngineChoice { .engine = *options.engine, .reason = "chosen by --engine" }
                            : bestEngine();
    std::cout << std::format("engine: {} ({})\n", api::executionEngineName(choice.engine), choice.reason);
    auto const engine = api::Engine { configFor(choice.engine) };

    // 3. Load: decode, validate, and lower or compile, once for every store.
    auto const module = engine.load(*bytes);
    if (!module)
        return std::unexpected { std::format(
            "cannot load '{}': {}", options.modulePath, api::describe(module.error())) };

    // A compiling engine may need to set the thread up (a signal stack) before it runs guest code.
    auto const thread = engine.prepareThread();
    if (!thread)
        return std::unexpected { std::string { "cannot prepare this thread to run guest code" } };

    // 4. A store, the host function the guest imports, and the instance.
    auto allocator = api::HeapMemoryAllocator {};
    // The store, its nestings fitted to this thread's stack: a main thread's stack is the system's choice
    // (1 MiB on Windows), and fewer nestings only make a deep Wasm -> host -> Wasm recursion trap sooner. The
    // default reserve (api::DefaultReservedStackBytes) keeps room below for this program's own frames and
    // for its host function's.
    auto storeOptions = api::StoreOptions {};
    storeOptions.stackFit = api::StackFit::FitToThisThread;
    auto const store = api::Store::create(engine, allocator, storeOptions);
    if (!store)
        return std::unexpected { std::format("cannot make a store: {}", describe(store.error())) };
    // env.log as a C++ function of its signature: the guest's arguments arrive as uint32_t, with no Values to
    // unpack, and compiled code calls it natively.
    auto const i32 = api::ValueType { .kind = api::ValueKind::I32 };
    auto imports = api::Imports {};
    imports.define("env",
                   "log",
                   api::FuncType { .params = { i32, i32 }, .results = {} },
                   api::makeTypedHostFunction<void(uint32_t, uint32_t)>(&hostLog));
    auto const instance = (*store)->instantiate(*module, imports);
    if (!instance)
        return std::unexpected { std::format(
            "cannot instantiate '{}': {}", options.modulePath, describe(instance.error())) };

    // 5. The calls: traps come back as values, never as exceptions.
    //    Each is a guest function called as a C++ function, its signature checked when it is looked up.
    auto const greet = instance->typed<void()>("greet");
    if (!greet)
        return std::unexpected { std::format("cannot call greet(): {}", describe(greet.error())) };
    if (auto const called = greet->call(**store); !called)
        return std::unexpected { std::format("greet() failed: {}", describe(called.error())) };

    auto const fib = instance->typed<int64_t(uint32_t)>("fib");
    if (!fib)
        return std::unexpected { std::format("cannot call fib(): {}", describe(fib.error())) };
    for (auto const n: std::array { 10U, 50U })
    {
        auto const value = fib->call(**store, n);
        if (!value)
            return std::unexpected { std::format("fib({}) failed: {}", n, describe(value.error())) };
        std::cout << std::format("fib({}) = {}\n", n, *value);
    }
    return {};
}

} // namespace

int main(int argc, char* argv[])
{
    auto const args = std::span<char* const> { argv, static_cast<std::size_t>(argc) };
    auto const options = parseOptions(args.subspan(1));
    if (!options)
    {
        std::cerr << "hello: " << options.error() << '\n' << Usage << '\n';
        return EXIT_FAILURE;
    }
    if (options->action == Action::Help)
    {
        std::cout << Usage << '\n';
        return EXIT_SUCCESS;
    }
    if (auto const ran = run(*options); !ran)
    {
        std::cerr << "hello: error: " << ran.error() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
