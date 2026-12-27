// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/testing/Programs.hpp>

#include <core/net/StandardStreams.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/cli/ComponentFeatures.hpp>
#include <isoline/cli/Reactor.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/dap/ComponentThreads.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

namespace isoline::dap::testing
{

namespace
{
    namespace component = isoline::component::api;

    /// The exit code of a guest that trapped, as `isoline run` gives it.
    constexpr auto TrapExit = int32_t { 134 };

    /// What a guest is made of.
    enum class ProgramKind : uint8_t
    {
        Module,    ///< A core module in the text format, whose export `run` is called.
        Component, ///< ComponentText, of which the export named is called.
        Threaded,  ///< ThreadedText, of which the export named is called, around loops-o0-v4.
        Command,   ///< The SDK's program tests/debug-components/command.c, with the argument named.
    };

    /// One guest.
    struct ProgramRow
    {
        std::string_view name; ///< The launch's `program`.
        ProgramKind kind;      ///< What it is made of.
        std::string_view text; ///< Its text, export or argument.
        std::size_t runs = 1;  ///< How many instances run beside each other, each a thread.
    };

    constexpr auto ComponentText = std::string_view { R"((component
      (core module $libc (table (export "t") 2 funcref))
      (core instance $libc (instantiate $libc))
      (core type $start (func (param i32)))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $suspend (canon thread.suspend))
      (core func $yield (canon thread.yield))
      (core module $m
        (import "" "t" (table 2 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "suspend" (func $suspend (result i32)))
        (import "" "yield" (func $yield (result i32)))
        (elem (i32.const 0) func $worker $trapping)
        (func $worker (param i32) (drop (call $yield)) (drop (call $suspend)))
        (func $trapping (param i32) (drop (call $yield)) (unreachable))
        (func $start-worker (call $resume-later (call $new (i32.const 0) (i32.const 0))))
        (func $sleeps (export "sleeps") (result i32) (call $suspend))
        (func $yields (export "yields") (result i32) (loop $again (drop (call $yield)) (br $again)) (unreachable))
        ;; The code YIELD: until its callback is called it has no stack, and that asks for the same again.
        (func $polls (export "polls") (result i32)
          (call $resume-later (call $new (i32.const 1) (i32.const 0)))
          (i32.const 1))
        (func $polled (export "polled") (param i32 i32 i32) (result i32) (i32.const 1))
        (func $busy (export "busy") (result i32) (loop $again (br $again)) (unreachable))
        (func $traps (export "traps") (result i32)
          (call $start-worker)
          (drop (call $yield))
          (drop (call $yield))
          (unreachable)))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "suspend" (func $suspend))
        (export "yield" (func $yield))))))
      (func (export "sleeps") async (result u32) (canon lift (core func $i "sleeps")))
      (func (export "yields") async (result u32) (canon lift (core func $i "yields")))
      (func (export "polls") async (result u32)
        (canon lift (core func $i "polls") async (callback (core func $i "polled"))))
      (func (export "busy") async (result u32) (canon lift (core func $i "busy")))
      (func (export "traps") async (result u32) (canon lift (core func $i "traps")))
    ))" };

    /// Calls `run` of a debug guest, and once more in a second thread. The first module stands for the guest.
    constexpr auto ThreadedText = std::string_view { R"((component
      (core module $guest (func (export "run") (result i32) (i32.const 0)))
      (core instance $guest (instantiate $guest))
      (alias core export $guest "run" (core func $run))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (core type $start (func (param i32)))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $yield (canon thread.yield))
      (core module $m
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "yield" (func $yield (result i32)))
        (import "" "run" (func $run (result i32)))
        (elem (i32.const 0) func $worker)
        (func $worker (param i32) (drop (call $run)))
        (func (export "threaded") (result i32)
          (call $resume-later (call $new (i32.const 0) (i32.const 0)))
          (call $run)
          (drop (call $yield))
          (drop (call $yield))))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "yield" (func $yield))
        (export "run" (func $run))))))
      (func (export "threaded") async (result u32) (canon lift (core func $i "threaded")))
    ))" };

    constexpr auto Programs = std::to_array<ProgramRow>({
        { .name = "returns.wat",
          .kind = ProgramKind::Module,
          .text = R"((module (import "host" "print" (func $print (param i32)))
                     (func (export "run") (call $print (i32.const 104)) (call $print (i32.const 105)))))" },
        { .name = "loops.wat",
          .kind = ProgramKind::Module,
          .text =
              R"((module (func $spin (loop $again (br $again))) (func $run (export "run") (call $spin))))" },
        { .name = "traps.wat",
          .kind = ProgramKind::Module,
          .text = R"((module (func $inner (unreachable)) (func $run (export "run") (call $inner))))" },
        { .name = "counts.wat",
          .kind = ProgramKind::Module,
          .text = R"((module (func $inner (param i32)) (func $run (export "run")
                     (call $inner (i32.const 1)) (call $inner (i32.const 2)) (call $inner (i32.const 3)))))" },
        { .name = "throws.wat", .kind = ProgramKind::Module, .text = R"((module (tag $t)
                     (func $clean-up (result exnref)
                       (block $caught (result exnref)
                         (try_table (catch_all_ref $caught) (throw $t)) (unreachable)))
                     (func (export "run")
                       (block $done (try_table (catch_all $done) (throw_ref (call $clean-up)))))))" },
        // The second of its tags, with a null, a function and an exception that was caught.
        { .name = "throws-values.wat", .kind = ProgramKind::Module, .text = R"((module
                     (tag $plain) (tag $refused (export "refused") (param externref funcref exnref))
                     (func $made (result exnref)
                       (block $all (result exnref) (try_table (catch_all_ref $all) (throw $plain)) (unreachable)))
                     (func $run (export "run")
                       (throw $refused (ref.null extern) (ref.func $run) (call $made)))))" },
        { .name = "calls-back.wat",
          .kind = ProgramKind::Module,
          .text = R"((module (import "host" "call" (func $call (param i32)))
                     (func (export "run") (call $call (i32.const 2)))
                     (func (unreachable))))" },
        { .name = "starts.wat",
          .kind = ProgramKind::Module,
          .text =
              R"((module (func $start (loop $again (br $again))) (func (export "run")) (start $start)))" },
        { .name = "works.wat", .kind = ProgramKind::Module, .text = R"((module
                     (import "host" "isAtWork" (func $is-at-work (result i32)))
                     (func $work (loop $again (br_if $again (call $is-at-work))))
                     (func $run (export "run") (call $work) (nop) (nop))))" },
        // Two functions that are a list of instructions, behind an import.
        { .name = "remembers.wat", .kind = ProgramKind::Module, .text = R"((module
                     (import "host" "print" (func $print (param i32)))
                     (memory 1) (data (i32.const 16) "hello")
                     (func $first (result i32) (local i64) (i32.load8_u (i32.const 16)))
                     (func $run (export "run") (result i32) (nop) (call $first))))" },
        { .name = "grows.wat", .kind = ProgramKind::Module, .text = R"((module (memory 1)
                     (func $run (export "run") (drop (memory.grow (i32.const 1))) (nop))))" },
        { .name = "remembers64.wat", .kind = ProgramKind::Module, .text = R"((module
                     (memory i64 1) (data (i64.const 16) "hello")
                     (func $run (export "run") (result i32) (nop) (i32.load8_u (i64.const 16)))))" },
        { .name = "unlisted.wat",
          .kind = ProgramKind::Module,
          .text = R"((module (func $run (export "run") (unreachable))))" },
        { .name = "nothing-to-run.wat", .kind = ProgramKind::Module, .text = "(module)" },
        { .name = "throws a number", .kind = ProgramKind::Module, .text = "(module)" },
        { .name = "waits.wat", .kind = ProgramKind::Module, .text = R"((module (memory 1 1 shared)
                     (func (export "run")
                       (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))))" },
        { .name = "sleeps", .kind = ProgramKind::Component, .text = "sleeps" },
        { .name = "yields", .kind = ProgramKind::Component, .text = "yields" },
        { .name = "polls twice", .kind = ProgramKind::Component, .text = "polls", .runs = 2 },
        { .name = "busy", .kind = ProgramKind::Component, .text = "busy" },
        { .name = "traps", .kind = ProgramKind::Component, .text = "traps" },
        { .name = "loops beside a thread", .kind = ProgramKind::Threaded, .text = "threaded" },
        { .name = "command", .kind = ProgramKind::Command, .text = "none" },
        { .name = "command sleep", .kind = ProgramKind::Command, .text = "sleep" },
        { .name = "two commands sleep", .kind = ProgramKind::Command, .text = "sleep", .runs = 2 },
        { .name = "command exit", .kind = ProgramKind::Command, .text = "exit" },
        { .name = "command trap", .kind = ProgramKind::Command, .text = "trap" },
    });

    /// The value of @p result.
    /// @throws std::runtime_error Where it has none.
    template <typename Value, typename Error>
    [[nodiscard]] Value valueOf(std::expected<Value, Error> result, std::string_view what)
    {
        if (!result.has_value())
            throw std::runtime_error { std::string { what } };
        return *std::move(result);
    }

    /// The bytes of a file.
    /// @param path It, below tests/.
    [[nodiscard]] std::vector<std::byte> fileOf(std::string_view path)
    {
        auto const text = valueOf(core::platform::NativeFileSystem::instance().readFile(
                                      std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / path),
                                  "the file is not there");
        auto const bytes = std::as_bytes(std::span { text });
        return { bytes.begin(), bytes.end() };
    }

    /// The component of ThreadedText, whose first module is loops-o0-v4: that has more than a text can say.
    [[nodiscard]] std::vector<std::byte> threadedComponent()
    {
        constexpr auto Preamble = std::size_t { 8 };
        auto const text = isoline::component::runtime::testing::componentOfText(ThreadedText);
        // Its first section is the module, whose size takes one byte.
        auto const parts = std::span { text };
        auto const rest = parts.subspan(Preamble + 2 + std::to_integer<std::size_t>(text[Preamble + 1]));
        auto const begin = parts.first(Preamble + 1);
        auto const guest = fileOf("debug-guests/loops-o0-v4.wasm");
        auto bytes = std::vector<std::byte> { begin.begin(), begin.end() };
        auto size = guest.size();
        while (size >= 0x80)
        {
            bytes.push_back(static_cast<std::byte>(size | 0x80U));
            size >>= 7U;
        }
        bytes.push_back(static_cast<std::byte>(size));
        bytes.insert(bytes.end(), guest.begin(), guest.end());
        bytes.insert(bytes.end(), rest.begin(), rest.end());
        return bytes;
    }

    [[nodiscard]] api::Engine debugEngine()
    {
        return api::Engine { api::EngineConfig { .features = FeatureSet::all(),
                                                 .engine = api::ExecutionEngine::Interpreter,
                                                 .debugCode = api::DebugCode::Emitted } };
    }

    /// A core module.
    class ModuleProgram final: public IDebuggee
    {
      public:
        /// @param name What it is called.
        /// @param bytes The module.
        /// @param debugger The debugger its store uses.
        /// @param output Where what it prints goes.
        /// @param isAtWork What the host's `isAtWork` says.
        ModuleProgram(std::string_view name,
                      std::span<std::byte const> bytes,
                      debug::Debugger& debugger,
                      IOutputSink& output,
                      std::atomic<bool> const& isAtWork):
            _engine { debugEngine() }, _debugger { &debugger }
        {
            add(name, bytes);
            auto const type = binary::FuncType { .params = { binary::I32 }, .results = {} };
            _imports.define(
                "host",
                "print",
                type,
                runtime::makeHostFunction([&output](runtime::HostContext& /*context*/,
                                                    std::span<runtime::Value const> args,
                                                    std::span<runtime::Value> /*results*/) noexcept
                                              -> std::expected<void, runtime::Abrupt> {
                    // A core module cannot wait for room: it writes on.
                    auto const byte =
                        std::array { static_cast<std::byte>(std::get<runtime::I32>(args[0]).bits) };
                    static_cast<void>(output.write(OutputCategory::Stdout, byte));
                    return {};
                }));
            _imports.define(
                "host",
                "call",
                type,
                runtime::makeHostFunction(
                    [](runtime::HostContext& context,
                       std::span<runtime::Value const> args,
                       std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                        auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                        return context.invoke(
                            caller.functions.at(std::get<runtime::I32>(args[0]).bits), {}, results);
                    }));
            _imports.define("host",
                            "isAtWork",
                            binary::FuncType { .params = {}, .results = { binary::I32 } },
                            runtime::makeHostFunction([&isAtWork](runtime::HostContext& /*context*/,
                                                                  std::span<runtime::Value const> /*args*/,
                                                                  std::span<runtime::Value> results) noexcept
                                                          -> std::expected<void, runtime::Abrupt> {
                                results[0] = runtime::I32 { isAtWork ? 1U : 0U };
                                return {};
                            }));
        }

        [[nodiscard]] std::span<ModuleEntry const> modules() const noexcept override
        {
            // One of them keeps its module to itself, as a launcher should not.
            return _modules.front().name == "unlisted.wat" ? std::span<ModuleEntry const> {} : _modules;
        }

        /// Adds a module, which is instantiated and run once those before it have returned.
        void add(std::string_view name, std::span<std::byte const> bytes)
        {
            _modules.push_back({ .name = std::string { name },
                                 .module = valueOf(_engine.load(bytes), "the module does not load") });
        }

        [[nodiscard]] GuestEnd run(IGuestGate& gate) override
        {
            if (gate.betweenTurns() == Turn::End)
                return { .exitCode = 1 };
            if (_modules.front().name == "throws a number")
                throw 7;
            auto const store = valueOf(api::Store::create(_engine,
                                                          _allocator,
                                                          { .limits = std::nullopt,
                                                            .stackFit = api::StackFit::FitToThisThread,
                                                            .debugger = _debugger }),
                                       "no store");
            {
                auto const lock = std::scoped_lock { _mutex };
                _interrupter = store->interrupter();
                if (_isToEnd)
                    _interrupter->interrupt();
            }
            auto end = GuestEnd {};
            for (auto const& each: _modules)
                if (end.error.empty())
                    end = runModule(*store, each.module, gate);
            return end;
        }

        /// How a program ends whose call failed. That the session ended it is no trap, as the CLI's launcher
        /// has it.
        [[nodiscard]] static GuestEnd failed(api::CallError const& error)
        {
            if (error.failure() == api::CallFailure::Interrupted)
                return { .exitCode = 1 };
            auto const* const trap = std::get_if<runtime::Trap>(&error.detail);
            return { .exitCode = TrapExit,
                     .error = trap != nullptr ? runtime::specMessage(*trap) : "uncaught" };
        }

        [[nodiscard]] GuestEnd runModule(api::Store& store, api::Module const& module, IGuestGate& gate)
        {
            auto const instance = store.instantiate(module, _imports);
            if (!instance.has_value())
            {
                auto const* const call = std::get_if<api::CallError>(&instance.error());
                return call != nullptr ? failed(*call)
                                       : GuestEnd { .exitCode = TrapExit, .error = "no instance" };
            }
            if (gate.betweenTurns() == Turn::End)
                return { .exitCode = 1 };
            auto const function = instance->function("run");
            if (!function.has_value())
                throw std::runtime_error { "there is no `run`" };
            // As the CLI's launcher does it.
            if (cli::initializesBefore(module, "run"))
                if (auto const called = instance->call(*instance->function(cli::ReactorInitializer), {}, {});
                    !called.has_value())
                    return failed(called.error());
            // The debug guests give a number, which is the exit code here.
            auto results = std::vector<api::Value>(function->type().results.size());
            auto const called = instance->call(*function, {}, results);
            if (called.has_value())
                return { .exitCode = results.empty()
                                         ? 0
                                         : static_cast<int32_t>(std::get<api::I32>(results.front()).bits) };
            return failed(called.error());
        }

        void wake() noexcept override {}

        void end() noexcept override
        {
            auto const lock = std::scoped_lock { _mutex };
            _isToEnd = true;
            if (_interrupter)
                _interrupter->interrupt();
        }

        [[nodiscard]] std::vector<ThreadEntry> threads() const override
        {
            return { { .id = 1, .name = "main" } };
        }
        [[nodiscard]] std::string trapText() const override { return {}; }

      private:
        api::Engine _engine;
        api::HeapMemoryAllocator _allocator {};
        debug::Debugger* _debugger;
        std::vector<ModuleEntry> _modules {};
        api::Imports _imports {};
        std::mutex _mutex; ///< Guards what follows.
        std::shared_ptr<api::Interrupter> _interrupter {};
        bool _isToEnd = false;
    };

    /// Standard output into a sink, whose write completes once there is room.
    class SinkStream final: public core::net::IOutputStream
    {
      public:
        SinkStream(core::net::EventLoop& loop, IOutputSink& sink, std::atomic<int> const& rooms) noexcept:
            _loop { &loop }, _sink { &sink }, _rooms { &rooms }
        {
        }

        [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
            std::vector<std::byte> bytes) override
        {
            auto const before = _rooms->load();
            if (_sink->write(OutputCategory::Stdout, bytes) == Room::Full)
                while (_rooms->load() == before)
                    co_await _loop->delay(std::chrono::microseconds { 0 });
            co_return bytes.size();
        }

      private:
        core::net::EventLoop* _loop;
        IOutputSink* _sink;
        std::atomic<int> const* _rooms; ///< How often there was room again.
    };

    /// A component, or the SDK's program with the WASI host's functions over a loop without a real clock: a
    /// guest that sleeps sleeps for ever.
    class ComponentProgram final: public IDebuggee
    {
      public:
        /// @param row It.
        /// @param debugger The debugger its store uses.
        /// @param output Where its standard output goes.
        /// @param isSleepOver ProgramLauncher's.
        ComponentProgram(ProgramRow const& row,
                         debug::Debugger& debugger,
                         IOutputSink& output,
                         std::atomic<bool>& isSleepOver):
            _row { &row },
            _isSleepOver { &isSleepOver },
            _engine { debugEngine() },
            // What `isoline debug` loads a command with.
            _config { .features = cli::componentFeaturesFor(cli::ComponentHosting::Command),
                      .debugger = &debugger },
            _component { loaded(row) },
            _output { _wasi.eventLoop(), output, _rooms }
        {
            _wasi.useOutput(_output);
            output.onRoom([this] {
                ++_rooms;
                _wakeup.ring();
            });
            for (auto const& module: _component.coreModules())
                // What the SDK puts behind its program are a shim and a fixup.
                _modules.push_back({ .name = std::format("module {}", _modules.size() + 1),
                                     .module = module,
                                     .role = row.kind == ProgramKind::Command && !_modules.empty()
                                                 ? ModuleRole::Glue
                                                 : ModuleRole::Program });
        }

        [[nodiscard]] std::span<ModuleEntry const> modules() const noexcept override { return _modules; }

        [[nodiscard]] GuestEnd run(IGuestGate& gate) override
        {
            auto end = runInStore(gate);
            _store.reset();
            return end;
        }

        void wake() noexcept override { _wakeup.ring(); }

        void end() noexcept override
        {
            {
                auto const lock = std::scoped_lock { _mutex };
                _isToEnd = true;
                if (_interrupter)
                    _interrupter->interrupt();
            }
            _wakeup.ring();
        }

        [[nodiscard]] std::vector<ThreadEntry> threads() const override
        {
            return _store.has_value() ? threadsOf(*_store) : std::vector<ThreadEntry> {};
        }

        [[nodiscard]] std::string trapText() const override { return _store->trapMessage(); }

      private:
        [[nodiscard]] component::Component loaded(ProgramRow const& row) const
        {
            using isoline::component::runtime::testing::componentOfText;
            auto bytes = std::vector<std::byte> {};
            if (row.kind == ProgramKind::Command)
                bytes = fileOf("debug-components/command-o0-v4.wasm");
            else if (row.kind == ProgramKind::Threaded)
                bytes = threadedComponent();
            else
                bytes = componentOfText(ComponentText);
            auto loader = component::EngineCoreModuleLoader { _engine };
            auto validator = component::EngineCoreModuleValidator { _engine };
            return valueOf(component::Component::load(_engine, bytes, _config, loader, validator),
                           "the component does not load");
        }

        [[nodiscard]] GuestEnd runInStore(IGuestGate& gate)
        {
            if (gate.betweenTurns() == Turn::End)
                return { .exitCode = 1 };
            auto linker = component::Linker { _config };
            auto host = wasi::WasiHost { _wasi.services(), {} };
            auto extension = std::unique_ptr<wasi::WasiContext> {};
            wasi::WasiContext* context = nullptr;
            auto const isCommand = _row->kind == ProgramKind::Command;
            if (isCommand)
            {
                if (!host.define(linker).has_value())
                    throw std::runtime_error { "the host is not defined" };
                auto grants = wasi::Grants {};
                grants.arguments = { "command", std::string { _row->text } };
                extension = valueOf(
                    _wasi.run(wasi::WasiContext::create(_wasi.services(), std::move(grants), {}, nullptr)),
                    "no context");
                context = extension.get();
            }
            _store.emplace(
                valueOf(component::ComponentStore::create(_engine, _allocator, _config, std::move(extension)),
                        "no store"));
            {
                auto const lock = std::scoped_lock { _mutex };
                _interrupter = _store->interrupter();
                if (_isToEnd)
                    _interrupter->interrupt();
            }
            auto instances = std::vector<component::ComponentInstance> {};
            auto calls = std::vector<component::PendingCall> {};
            for ([[maybe_unused]] auto const run: std::views::iota(std::size_t { 0 }, _row->runs))
            {
                auto& instance =
                    instances.emplace_back(valueOf(_store->instantiate(_component, linker), "no instance"));
                auto const function = instance.function(isCommand ? "wasi:cli/run@0.3.2#run" : _row->text);
                if (!function.has_value() || !function->has_value())
                    throw std::runtime_error { "there is no such export" };
                auto arguments = instance.argumentsFor(**function);
                if (!arguments.has_value())
                    throw std::runtime_error { "no arguments" };
                auto call = _store->callAsync(**function, valueOf(arguments->finish(), "no arguments"));
                if (!call.has_value())
                    return failed(call.error(), context);
                calls.push_back(*std::move(call));
            }
            return drive(gate, calls, context);
        }

        /// Turns the store's loop and the event loop until every call is over.
        [[nodiscard]] GuestEnd drive(IGuestGate& gate,
                                     std::span<component::PendingCall const> calls,
                                     wasi::WasiContext const* context)
        {
            while (std::ranges::contains(
                calls, component::PendingState::Running, &component::PendingCall::state))
            {
                if (gate.betweenTurns() == Turn::End)
                    return { .exitCode = 1 };
                if (_isSleepOver->exchange(false))
                    _wasi.clock().advance(std::chrono::seconds { 1 });
                auto const ticked = _store->tick();
                if (!ticked.has_value())
                    return failed(ticked.error(), context);
                auto const turned = _wasi.eventLoop().runOnce(core::platform::SteadyDuration::zero());
                if (*ticked != component::TickResult::Ran && turned.idle)
                    _wakeup.wait();
            }
            return {};
        }

        [[nodiscard]] static GuestEnd failed(component::ComponentCallError const& error,
                                             wasi::WasiContext const* context)
        {
            if (context != nullptr)
                if (auto const exit = context->exitRequest(); exit.has_value())
                    return { .exitCode = exit->code };
            // As the CLI's launcher does it: the session's end is no trap.
            if (error.failure == component::ComponentCallFailure::Interrupted)
                return { .exitCode = 1 };
            return { .exitCode = TrapExit, .error = error.message() };
        }

        ProgramRow const* _row;
        std::atomic<bool>* _isSleepOver;
        api::Engine _engine;
        api::HeapMemoryAllocator _allocator {};
        component::ComponentConfig _config;
        component::Component _component;
        std::vector<ModuleEntry> _modules {};
        std::atomic<int> _rooms { 0 };
        Wakeup _wakeup {};
        wasi::testing::WasiFixture _wasi {};
        SinkStream _output;
        std::optional<component::ComponentStore> _store {};
        std::mutex _mutex; ///< Guards what follows.
        std::shared_ptr<api::Interrupter> _interrupter {};
        bool _isToEnd = false;
    };

    [[nodiscard]] Loaded loadedGuest(std::string_view name,
                                     json::Value const& arguments,
                                     debug::Debugger& debugger,
                                     IOutputSink& output,
                                     std::atomic<bool> const& isAtWork)
    {
        auto const fileOfGuest = [](std::string_view guest) {
            return fileOf(std::format("debug-guests/{}.wasm", guest));
        };
        // Of several, the first makes the program, and the others are added.
        auto rest = name.substr(0, name.size() - std::string_view { ".wasm" }.size());
        auto const takeFirst = [&rest] {
            auto const first = rest.substr(0, rest.find('+'));
            rest.remove_prefix(std::min(first.size() + 1, rest.size()));
            return first;
        };
        auto const isAlone = !name.contains('+');
        auto const first = takeFirst();
        auto program = std::make_unique<ModuleProgram>(
            isAlone ? name : first, fileOfGuest(first), debugger, output, isAtWork);
        while (!rest.empty())
        {
            auto const next = takeFirst();
            program->add(next, fileOfGuest(next));
        }
        auto loaded =
            Loaded { .debuggee = std::move(program), .usedKeys = { "program", "sourceMap", "formatters" } };
        if (auto const* const files = arguments["formatters"].asObject(); files != nullptr)
            for (auto const& file: *files)
                loaded.ruleFiles.push_back({ .path = std::string { file.name },
                                             .text = std::string { file.value.asString().value_or("") } });
        if (auto const* const pairs = arguments["sourceMap"].asObject(); pairs != nullptr)
            for (auto const& pair: *pairs)
                loaded.sourceMap.push_back({ .debugInformation = std::string { pair.name },
                                             .client = std::string { pair.value.asString().value_or("") } });
        return loaded;
    }
} // namespace

void Wakeup::ring() noexcept
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _state = State::Rung;
    }
    _changed.notify_all();
}

void Wakeup::wait()
{
    auto lock = std::unique_lock { _mutex };
    _changed.wait(lock, [&] { return _state == State::Rung; });
    _state = State::Quiet;
}

std::expected<Loaded, LaunchError> ProgramLauncher::load(json::Value const& arguments,
                                                         debug::Debugger& debugger,
                                                         IOutputSink& output)
{
    if (whileLoading)
        whileLoading();
    auto const name = arguments["program"].asString().value_or("");
    if (name == "throws in load")
        throw std::runtime_error { "the launcher threw" };
    if (name == "throws a number in load")
        throw 7;
    if (name == "gives nothing")
        return Loaded {};
    if (name.ends_with(".wasm"))
        return loadedGuest(name, arguments, debugger, output, isAtWork);
    auto const row = std::ranges::find(Programs, name, &ProgramRow::name);
    if (row == Programs.end())
        return std::unexpected { LaunchError { .message = std::format("there is no program `{}`", name) } };
    auto loaded = Loaded { .usedKeys = { "program" } };
    if (row->kind == ProgramKind::Module)
        loaded.debuggee = std::make_unique<ModuleProgram>(
            row->name,
            valueOf(text::compileText(row->text, text::TextLimits {}), "the text is no module"),
            debugger,
            output,
            isAtWork);
    else
        loaded.debuggee = std::make_unique<ComponentProgram>(*row, debugger, output, isSleepOver);
    return loaded;
}

} // namespace isoline::dap::testing
