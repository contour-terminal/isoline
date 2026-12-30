// SPDX-License-Identifier: Apache-2.0
#pragma once

// Compiled code run as the Compiled engine will run it, for the execution suites and the compiler's executed
// tests (P5 Tasks 14 and 15): compileModule() takes a module through the Compiler and seals it;
// CompiledInstance instantiates it in a store of its own through a CompiledExecutor, and calls its functions
// as an embedder does (runtime::invokeChecked()), or through another trampoline, or runs a stub within a lent
// budget. Test support, linked into no shipped binary.
//
// A compile here may rewrite each function's IR between the passes and selection (IrRewrite), through a
// target that wraps the real one: IR no translation emits, such as a function stripped of translation's own
// numeric checks (withoutNumericChecks()), so that what a backend's lowering checks by itself decides a run.
// The seam is this harness's alone; the Compiler has none. So is the other one the target gives: a compile
// may name the features its target lowers (ITarget::loweredFeatures()), where a backend's executed tests run
// the rows of a feature it lowers in part, before CompilerFeatureTable's lowered column names it (P5b's
// staged SIMD on x86-64).

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::execution::testing
{

/// The validated module of the WebAssembly text @p wat (Require: it compiles and validates with every
/// feature), every proposal runnable, as the compiled engine validates it.
[[nodiscard]] std::shared_ptr<validate::ValidatedModule const> moduleOf(std::string_view wat);

/// Where the last entry adapter of @p code ends: what lies past it are the typed entries, each after its pad,
/// and the unwind table.
/// @param code The code of a module with a function.
/// @return The offset.
[[nodiscard]] inline uint32_t adaptersEndOf(compiler::CompiledCode const& code)
{
    auto const frame = std::ranges::find(
        code.frames, code.adapterOffsets.back(), &compiler::FrameDescription::functionOffset);
    Require(frame != code.frames.end());
    return frame->functionOffset + frame->functionBytes;
}

/// Whether @p frame of @p code is the pad before a typed entry: a frame of no records, all zeros, that ends
/// where the entry begins.
/// @param code The code.
/// @param frame One of its frames.
/// @return Whether it is.
[[nodiscard]] inline bool isTypedEntryPad(compiler::CompiledCode const& code,
                                          compiler::FrameDescription const& frame)
{
    return frame.recordCount == 0 && frame.prologueBytes == 0
           && std::ranges::contains(code.typedEntryOffsets, frame.functionOffset + frame.functionBytes)
           && std::ranges::all_of(std::span { code.code }.subspan(frame.functionOffset, frame.functionBytes),
                                  [](std::byte value) { return value == std::byte { 0 }; });
}

/// A compile for @p architecture and this host's ABI, in @p mode, with @p features: what a backend's own
/// suites compile for (a feature the running CPU lacks is the test's to avoid).
[[nodiscard]] compiler::CompileConfig configFor(compiler::machine::Architecture architecture,
                                                runtime::ExecutionMode mode,
                                                compiler::machine::CpuFeatures features);

/// A compile for this host's ABI and the backend the compiled engine offers on it (x86-64 where it offers
/// none), in @p mode, with @p features: what code the engine's suites run is compiled for.
[[nodiscard]] compiler::CompileConfig hostConfig(runtime::ExecutionMode mode,
                                                 compiler::machine::CpuFeatures features);

/// hostConfig() of guard-page code (BoundsMode::GuardPages) relying on @p layout. A host whose backend
/// withholds guard-page code refuses to compile it: a case that runs the code first calls
/// requireGuardPageCode().
/// @param mode The mode.
/// @param layout The layout the code relies on; well-formed (checked).
[[nodiscard]] compiler::CompileConfig guardConfig(runtime::ExecutionMode mode, runtime::MemoryLayout layout);

/// guardConfig() where the host's backend offers guard-page code, else the same for the first backend whose
/// target row does: what a case compiles, seals or registers on any host, and never runs.
/// @param mode The mode.
/// @param layout The layout the code relies on; well-formed (checked).
[[nodiscard]] compiler::CompileConfig compileOnlyGuardConfig(runtime::ExecutionMode mode,
                                                             runtime::MemoryLayout layout);

/// Whether the engine's suites execute compiled code on this host (execution::hostRunsCompiledCode()).
using execution::hostRunsCompiledCode;

/// Whether this host runs @p architecture's code: where that backend's own suites execute it, offered by the
/// engine or not.
[[nodiscard]] bool hostRuns(compiler::machine::Architecture architecture) noexcept;

/// Store limits whose requiredNativeStack() a test thread holds, the main thread of every platform included
/// (Windows' 1 MiB too): what the harness's stores have unless a test says otherwise, so that Deterministic
/// code, whose executor refuses a thread with less than the grant left, runs anywhere.
inline constexpr auto HarnessLimits =
    runtime::StoreLimits { .maxCallDepth = 500, .maxStackValues = 4'096, .maxNestedInvocations = 4 };

/// A rewrite of each function's IR after the passes, right before selection: what a test compiles IR with
/// that no translation emits. None for a compile as the engine's.
using IrRewrite = std::function<void(compiler::intermediate::Function&)>;

/// @p function without the trapIfs translation puts before a numeric instruction (translation's
/// NumericRules checks): a division's zero divisor and overflowing quotient, a truncation's NaN and
/// out-of-range operand. The instruction is left to trap by its backend's lowering alone.
void withoutNumericChecks(compiler::intermediate::Function& function);

/// Compiles @p module for @p config through the Compiler (on a budget no test reaches), and seals it,
/// registering guard-page code with @p handler (Require: sealed and, for guard-page code, registered).
/// @param handler The process's fault handler for guard-page code; null for explicit code.
/// @param memory What seals it; the system's (systemCodeMemory()) when null.
/// @param rewrite Applied to each function before selection; none for none.
/// @param lowered The features the target lowers; none for its backend's (compiler::moduleFeatures() of the
///                architecture).
/// @param contextSlots The imports compiled as context slot accesses (Compiler::compile()).
/// @return The module's code; or the compile error.
[[nodiscard]] std::expected<std::shared_ptr<CompiledModuleCode const>, compiler::CompileError> compileModule(
    validate::ValidatedModule const& module,
    compiler::CompileConfig const& config,
    std::shared_ptr<FaultHandler> const& handler = nullptr,
    ICodeMemory* memory = nullptr,
    IrRewrite rewrite = {},
    std::optional<FeatureSet> lowered = {},
    std::span<runtime::ContextSlotImport const> contextSlots = {});

/// Whether a store is interrupted before its first call.
enum class Interruption : uint8_t
{
    None,    ///< Not interrupted.
    Pending, ///< Interrupted once set up, so that the first poll of every call ends it.
};

/// How a CompiledInstance's store is set up.
struct InstanceOptions
{
    runtime::StoreLimits limits = HarnessLimits; ///< The store's limits.
    runtime::IPollObserver* observer = nullptr;  ///< Its poll observer; none when null.
    /// The native stack an invocation is granted; none for requiredNativeStack(limits).
    std::optional<uint64_t> nativeStackBytes {};
    /// Adds the imports to the store and returns them, in import order; none when null.
    std::function<std::vector<runtime::ExternValue>(runtime::Store&)> imports {};
    Interruption interruption = Interruption::None; ///< Whether the store is interrupted once set up.
    /// Where the calling thread's stack ends; the thread's own (ThreadStackBounds) when null. Referenced, so
    /// it must outlive the instance.
    IStackBounds const* bounds = nullptr;
    /// How the store's floating-point scopes switch the rounding mode; the C library's when null.
    /// Referenced, so it must outlive the instance.
    runtime::IRoundingMode* roundingMode = nullptr;
    /// The process's fault handler, which guard-page code registers with (Require: set for it). The store of
    /// guard-page code reserves its memories with the code's layout (runtime::ReservedMemoryAllocator).
    std::shared_ptr<FaultHandler> faultHandler {};
    /// What seals the code; the system's (systemCodeMemory()) when null. Referenced, so it must outlive the
    /// instance.
    ICodeMemory* codeMemory = nullptr;
    /// The features the code's target lowers (compileModule()); none for its backend's.
    std::optional<FeatureSet> lowered {};
    /// The imports the code takes for context slot accesses (compileModule()).
    std::vector<runtime::ContextSlotImport> contextSlots {};
};

/// A compiled module instantiated in a store of its own, run by a CompiledExecutor of its config's mode.
class CompiledInstance
{
  public:
    /// Compiles @p module for @p config and instantiates it through a CompiledExecutor (Require: the executor
    /// is created, and the instance is).
    /// @param rewrite Applied to each function before selection (compileModule()); none for none.
    /// @return The instance; or the compile error.
    [[nodiscard]] static std::expected<std::unique_ptr<CompiledInstance>, compiler::CompileError> create(
        std::shared_ptr<validate::ValidatedModule const> module,
        compiler::CompileConfig const& config,
        InstanceOptions options = {},
        IrRewrite rewrite = {});

    /// Instantiates @p code, compiled from @p module and sealed already (the code of a precompiled payload,
    /// say, decoded and sealed by the test), through a CompiledExecutor of its mode (Require: the executor is
    /// created, and the instance is).
    /// @return The instance.
    [[nodiscard]] static std::unique_ptr<CompiledInstance> fromCode(
        std::shared_ptr<validate::ValidatedModule const> module,
        std::shared_ptr<CompiledModuleCode const> code,
        InstanceOptions options = {});

    CompiledInstance(CompiledInstance const&) = delete;
    CompiledInstance(CompiledInstance&&) = delete;
    CompiledInstance& operator=(CompiledInstance const&) = delete;
    CompiledInstance& operator=(CompiledInstance&&) = delete;
    ~CompiledInstance() = default;

    /// Calls the function of code index @p codeIndex with @p arguments, as the embedder does
    /// (runtime::invokeChecked()).
    /// @return Its results; or how it ended abruptly.
    [[nodiscard]] std::expected<std::vector<runtime::Value>, runtime::Abrupt> call(
        uint32_t codeIndex, std::span<runtime::Value const> arguments);

    /// Invokes the function at @p address of the store with @p arguments, as the embedder does
    /// (runtime::invokeChecked()): a host function too.
    /// @return Its results; or how it ended abruptly.
    [[nodiscard]] std::expected<std::vector<runtime::Value>, runtime::Abrupt> invoke(
        runtime::FuncAddr address, std::span<runtime::Value const> arguments);

    /// Runs @p work within an outermost invocation whose budget is lent, as an entry lends it before the
    /// trampoline: what a test that calls a stub directly runs it in. The budget is settled after.
    void lent(std::function<void(compiler::ExecutionState&, compiler::InstanceContext const&)> const& work);

    /// The store.
    [[nodiscard]] runtime::Store& store() noexcept { return _store; }

    /// The execution state, as the last call left it.
    [[nodiscard]] compiler::ExecutionState const& state() const noexcept;

    /// The code.
    [[nodiscard]] CompiledModuleCode const& code() const noexcept { return *_code; }

    /// The instance's context.
    [[nodiscard]] compiler::InstanceContext const& context() const noexcept;

    /// The executor's record.
    [[nodiscard]] ExecutorRecord& record() noexcept;

    /// The executor.
    [[nodiscard]] CompiledExecutor& executor() noexcept { return *_executor; }

    /// The address of the function of code index @p codeIndex.
    [[nodiscard]] runtime::FuncAddr addressOf(uint32_t codeIndex) const;

    /// Calls the function of code index @p codeIndex through @p entry instead of the module's trampoline, in
    /// an outermost invocation: what a test that wraps the trampoline (sentinels in the callee-saved
    /// registers) runs.
    /// @return Its results; or how it ended abruptly.
    [[nodiscard]] std::expected<std::vector<runtime::Value>, runtime::Abrupt> callThrough(
        compiler::EntryTrampoline entry, uint32_t codeIndex, std::span<runtime::Value const> arguments);

    /// Compiles @p module with this instance's config and instantiates it in the same store, through the same
    /// executor, with @p imports: a second instance that the first one's exports can be imported into, so
    /// that a call crosses instances (Require: instantiated).
    /// @return The new instance's functions' addresses, its imports' first; or the compile error.
    [[nodiscard]] std::expected<std::vector<runtime::FuncAddr>, compiler::CompileError> instantiateBeside(
        std::shared_ptr<validate::ValidatedModule const> const& module,
        std::vector<runtime::ExternValue> imports);

    /// instantiateBeside() of @p module compiled with @p config instead of this instance's: a module of other
    /// features (one compiled without exception handling, whose calls are no sites) in the same store.
    /// @return The new instance's functions' addresses, its imports' first; or the compile error.
    [[nodiscard]] std::expected<std::vector<runtime::FuncAddr>, compiler::CompileError> instantiateBeside(
        std::shared_ptr<validate::ValidatedModule const> const& module,
        compiler::CompileConfig const& config,
        std::vector<runtime::ExternValue> imports);

    /// The code of every instance instantiateBeside() added, in the order it added them.
    [[nodiscard]] std::span<std::shared_ptr<CompiledModuleCode const> const> besideCode() const noexcept
    {
        return _besideCode;
    }

  private:
    CompiledInstance(std::shared_ptr<validate::ValidatedModule const> module,
                     std::shared_ptr<CompiledModuleCode const> code,
                     InstanceOptions options);

    std::shared_ptr<validate::ValidatedModule const> _module;
    std::shared_ptr<CompiledModuleCode const> _code;
    InstanceOptions _options;
    ThreadStackBounds _threadBounds;
    platform::SystemVirtualMemory _virtualMemory;
    /// The code's memories: reserved with its layout for guard-page code, on the heap otherwise.
    std::unique_ptr<runtime::IMemoryAllocator> _allocator;
    runtime::Store _store;
    std::unique_ptr<CompiledExecutor> _executor;
    uint32_t _instance = 0;
    /// The code of every instance instantiateBeside() added, kept as long as the store.
    std::vector<std::shared_ptr<CompiledModuleCode const>> _besideCode;
};

/// What a test reaches of a CompiledExecutor's state, which it keeps to itself otherwise.
struct ExecutorInternals
{
    /// @p executor's execution state for @p store.
    [[nodiscard]] static compiler::ExecutionState& state(CompiledExecutor& executor, runtime::Store& store)
    {
        return *executor.bindingOf(store).state;
    }

    /// @p executor's record for @p store.
    [[nodiscard]] static ExecutorRecord& record(CompiledExecutor& executor, runtime::Store& store)
    {
        return executor.bindingOf(store).record;
    }

    /// @p executor's poll gate for @p store.
    [[nodiscard]] static runtime::PollGate& gate(CompiledExecutor& executor, runtime::Store& store)
    {
        return executor.bindingOf(store).gate;
    }

    /// The context of the instance @p moduleInstance of @p store (Require: prepared).
    [[nodiscard]] static compiler::InstanceContext const& context(CompiledExecutor& executor,
                                                                  runtime::Store& store,
                                                                  uint32_t moduleInstance)
    {
        auto const& instances = executor.bindingOf(store).instances;
        Require(moduleInstance < instances.size() && instances[moduleInstance] != nullptr);
        return instances[moduleInstance]->context;
    }

    /// An executor made whatever the host: what a test on a host without a compiled backend sets a store up
    /// with for calling stubs directly, which runs no generated code. CompiledExecutor::create() refuses such
    /// a host (NoBackendForHost).
    [[nodiscard]] static std::unique_ptr<CompiledExecutor> createOnAnyHost(CompiledExecutorConfig config,
                                                                           IStackBounds const& stackBounds)
    {
        return std::unique_ptr<CompiledExecutor> { new CompiledExecutor { std::move(config), stackBounds } };
    }

    /// CompiledExecutor::invoke() through @p trampoline instead of the module's.
    [[nodiscard]] static std::expected<void, runtime::Abrupt> enterThrough(
        CompiledExecutor& executor,
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> args,
        std::span<runtime::Value> results,
        compiler::EntryTrampoline trampoline)
    {
        return executor.enter(store, function, args, results, trampoline);
    }
};

/// Calls @p entry's stub with @p state, @p context and @p words, one per operand it takes (Require).
[[nodiscard]] inline compiler::StubResult callStub(StubEntry const& entry,
                                                   compiler::ExecutionState& state,
                                                   compiler::InstanceContext const& context,
                                                   std::span<uint64_t const> words)
{
    Require(words.size() == operandCountOf(entry));
    auto const callWith =
        [&]<std::size_t Operands>(std::integral_constant<std::size_t, Operands> /*operands*/) {
            return [&]<std::size_t... Index>(std::index_sequence<Index...> /*indices*/) {
                return std::get<Operands>(entry)(&state, &context, words[Index]...);
            }(std::make_index_sequence<Operands> {});
        };
    switch (entry.index())
    {
        case 0: return callWith(std::integral_constant<std::size_t, 0> {});
        case 1: return callWith(std::integral_constant<std::size_t, 1> {});
        case 2: return callWith(std::integral_constant<std::size_t, 2> {});
        case 3: return callWith(std::integral_constant<std::size_t, 3> {});
        case 4: return callWith(std::integral_constant<std::size_t, 4> {});
        default: return callWith(std::integral_constant<std::size_t, 5> {});
    }
}

/// What the reference interpreter ended a call with, for comparing compiled code against it.
struct ReferenceRun
{
    std::expected<std::vector<runtime::Value>, runtime::Abrupt> outcome; ///< Its results, or how it ended.
    uint64_t steps = 0;                                                  ///< The steps it took.
    uint64_t collections = 0; ///< The collections its store completed (Store::completedCollections()).
};

/// Runs the function of code index @p codeIndex of @p module with @p arguments on the reference interpreter,
/// in a store set up as @p options says.
[[nodiscard]] ReferenceRun runReference(std::shared_ptr<validate::ValidatedModule const> const& module,
                                        uint32_t codeIndex,
                                        std::span<runtime::Value const> arguments,
                                        InstanceOptions const& options = {});

} // namespace isoline::execution::testing
