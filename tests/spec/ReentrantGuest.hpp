// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ScriptRunner.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppedStore.hpp"
#include "StopRelay.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

// Guests that a host function calls again, which no script of the spec suite has.

namespace isoline::spectest::testing
{

/// A guest whose host functions call it again. Its imports are "host" "pass" and "host" "swallow" of type
/// (i32) -> (i32): each calls the function exported as "inner" of the instance that called it with its
/// argument, and gives back what that gives. Where the call traps or throws, "pass" does so too, and
/// "swallow" returns 1000.
class ReentrantGuest
{
  public:
    /// @param wat The module, one of reentrantModules().
    /// @param engine The reference interpreter, or the interpreter with debug code.
    /// @param stops Told of every instruction; null for a guest under a debugger that steps through it
    /// instead
    ///        (SteppedStore), which only debug code has.
    /// @param stepping What the debugger's client does, where there is one.
    ReentrantGuest(std::string_view wat,
                   SpecEngine const& engine,
                   IStopObserver* stops,
                   SteppingOptions const& stepping = {}):
        _config { engineConfigOf(FeatureSet::all(), engine, nullptr) },
        _stepped { stops != nullptr ? nullptr
                                    : std::make_unique<SteppedStore>(
                                          _config, runtime::StoreLimits {}, _allocator, engine, stepping) },
        _relay { stops != nullptr ? std::make_unique<StopRelay>(*stops, _plain, atStopOf(engine)) : nullptr },
        _plain { runtime::StoreLimits {},
                 runtime::StoreServices {
                     .allocator = _allocator, .debugHook = _relay.get(), .collector = engine.collector } },
        _store { _stepped ? _stepped->runtimeStore() : _plain }
    {
        auto const isReference = engine.row->engine == runtime::ExecutionEngine::Reference;
        if (isReference)
            _executor = std::make_unique<reference::ReferenceInterpreter>(
                static_cast<reference::IInstructionObserver&>(*_relay));
        else if (!_stepped)
        {
            auto made =
                engine.row->executor(api::engines::ExecutorRequest { .config = _config,
                                                                     .limits = _store.limits(),
                                                                     .stackBounds = _stackBounds,
                                                                     .alternateStack = _alternateStack });
            REQUIRE(made.has_value());
            _executor = std::move(*made);
        }
        auto const bytes = text::compileText(wat, text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = validate::ValidatedModule::load(*bytes,
                                                            FeatureSet::all(),
                                                            binary::DecodeLimits {},
                                                            validate::BodyOrder::InSectionOrder,
                                                            FeatureSet::none(),
                                                            binary::InstructionOffsets::Recorded);
        REQUIRE(module.has_value());
        auto const code =
            isReference ? api::engines::CodeOutcome { nullptr }
                        : engine.row->code(
                              **module, {}, _config, _config.identity(), compiler::CompileCancellation {});
        REQUIRE(code.has_value());
        if (_stepped)
            _stepped->prepare(*module, *code);
        auto const imports = std::array { reentering(OnFailure::Pass), reentering(OnFailure::Swallow) };
        auto const instance = runtime::instantiate(_store, executor(), *module, *code, imports);
        REQUIRE(instance.has_value());
        _instance = *instance;
    }

    /// Calls every export in every way: each ending of "inner", with it nested up to two levels further.
    /// @return What each call gave: its result, "trap" or "exception".
    [[nodiscard]] std::vector<std::string> callEverything()
    {
        auto outcomes = std::vector<std::string> {};
        for (auto const ending: { 0U, 1U, 2U })
        {
            outcomes.push_back(call("ending", ending));
            for (auto const name: { "only", "below", "caught" })
                for (auto const levels: { 0U, 1U, 2U })
                    outcomes.push_back(call(name, levels));
        }
        return outcomes;
    }

    /// How many collections its store completed.
    [[nodiscard]] uint64_t collections() const noexcept { return _store.completedCollections(); }

    /// What the debugger's client saw, of a guest that has one.
    [[nodiscard]] SteppingHandler const& handler() const { return _stepped->handler(); }

  private:
    /// What a host function makes of a call that traps or throws.
    enum class OnFailure : uint8_t
    {
        Pass,
        Swallow,
    };

    [[nodiscard]] runtime::ICodeExecutor& executor() noexcept
    {
        return _stepped ? _stepped->executor() : *_executor;
    }

    /// Calls the exported function @p name, of type (i32) -> (i32).
    [[nodiscard]] std::string call(std::string_view name, uint32_t argument)
    {
        auto const arguments = std::array { runtime::Value { runtime::I32 { argument } } };
        auto results = std::array<runtime::Value, 1> {};
        auto const called =
            runtime::invokeChecked(_store, executor(), exported(_store, _instance, name), arguments, results);
        if (called.outcome)
            return std::to_string(std::get<runtime::I32>(results[0]).bits);
        return std::holds_alternative<runtime::Thrown>(called.outcome.error()) ? "exception" : "trap";
    }

    [[nodiscard]] static runtime::FuncAddr exported(runtime::Store const& store,
                                                    uint32_t instance,
                                                    std::string_view name)
    {
        for (auto const& [exportName, value]: store.moduleInstance(instance).exports)
            if (exportName == name)
                return value.address;
        throw std::out_of_range { std::string { name } };
    }

    [[nodiscard]] runtime::ExternValue reentering(OnFailure onFailure)
    {
        auto function = runtime::makeHostFunction(
            [onFailure](runtime::HostContext& context,
                        std::span<runtime::Value const> args,
                        std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                auto called = context.invoke(
                    exported(context.store(), context.callerInstance().value(), "inner"), args, results);
                if (called || onFailure == OnFailure::Pass)
                    return called;
                results[0] = runtime::I32 { 1000 };
                return {};
            });
        auto const address = _store.addHostFunction(
            binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } }, std::move(function));
        REQUIRE(address.has_value());
        return { .kind = binary::ExternKind::Func, .address = *address };
    }

    api::EngineConfig _config;
    runtime::HeapMemoryAllocator _allocator;
    execution::ThreadStackBounds _stackBounds;
    std::shared_ptr<platform::IAlternateStack> _alternateStack;
    std::unique_ptr<SteppedStore> _stepped; ///< Null without a debugger.
    std::unique_ptr<StopRelay> _relay;      ///< Null with one.
    runtime::Store _plain;                  ///< The store of a guest without a debugger, else empty.
    runtime::Store& _store;                 ///< The one of the two the guest is in.
    std::unique_ptr<runtime::ICodeExecutor> _executor;
    uint32_t _instance = 0;
};

/// A module whose exports call a host function in one way each: "only" with the caller the one frame of its
/// invocation, "below" with another frame and its operands below it, "caught" with that one catching what is
/// thrown. "inner", which the host functions call, calls the host function again as often as its argument
/// says, then ends as "ending" was told: it returns (0), traps (1) or throws (2). The frames that wait hold
/// objects, among their locals and their operands, and read them once they go on.
/// @param host $pass or $swallow.
/// @param way The call, of the argument in local 0.
[[nodiscard]] inline std::string reentrantModule(std::string_view host, std::string_view way)
{
    return std::format(R"((module
        (type $t (func (param i32) (result i32)))
        (type $box (struct (field i32)))
        (import "host" "pass" (func $pass (type $t)))
        (import "host" "swallow" (func $swallow (type $t)))
        (tag $e (param i32))
        (global $ending (mut i32) (i32.const 0))
        (table funcref (elem {0}))
        (func (export "ending") (type $t) (global.set $ending (local.get 0)) (i32.const 0))
        (func (export "inner") (type $t) (local $mark (ref null $box))
            (local.set $mark (struct.new $box (i32.const 77)))
            (if (local.get 0)
                (then (return (i32.add (i32.const 3) (call {0} (i32.sub (local.get 0) (i32.const 1)))))))
            (if (i32.eq (global.get $ending) (i32.const 1)) (then (unreachable)))
            (if (i32.eq (global.get $ending) (i32.const 2)) (then (throw $e (i32.const 9))))
            (i32.const 5))
        (func $only (export "only") (type $t) (local $mark f64) (local $box (ref null $box))
            (nop) (nop) ;; so that no call of a host function has the index of a call of $only
            (local.set $mark (f64.const 1.5))
            (local.set $box (struct.new $box (i32.const 100)))
            (struct.new $box (i32.const 200))
            {1}
            (local.set 0)
            (struct.get $box 0)
            (i32.add (struct.get $box 0 (local.get $box)))
            (i32.add (local.get 0)))
        (func (export "below") (type $t) (local $mark i64) (local $list (ref null $box))
            (local.set $mark (i64.const 88))
            (local.set $list (struct.new $box (i32.const 300)))
            (struct.new $box (i32.const 400))
            (call $only (local.get 0))
            (local.set 0)
            (struct.get $box 0)
            (i32.add (struct.get $box 0 (local.get $list)))
            (i32.add (local.get 0)))
        (func (export "caught") (type $t)
            (block $h (result i32)
                (i32.add (i32.const 43)
                    (try_table (result i32) (catch $e $h) (call $only (local.get 0))))))))",
                       host,
                       way);
}

/// reentrantModule() of each host function, reached by a call and by every tail call.
[[nodiscard]] inline std::vector<std::string> reentrantModules()
{
    auto modules = std::vector<std::string> {};
    for (std::string_view const host: { "$pass", "$swallow" })
        for (auto const& way:
             { std::format("(call {} (local.get 0))", host),
               std::format("(return_call {} (local.get 0))", host),
               std::string { "(return_call_indirect (type $t) (local.get 0) (i32.const 0))" },
               std::format("(return_call_ref $t (local.get 0) (ref.func {}))", host) })
            modules.push_back(reentrantModule(host, way));
    return modules;
}

} // namespace isoline::spectest::testing
