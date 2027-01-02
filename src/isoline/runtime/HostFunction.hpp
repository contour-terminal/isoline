// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

class BorrowedRoots; // HostRoots.hpp

/// What a host function reaches its store and the guest through, for the one call it is in.
///
/// The store is read-only: what a host writes (an exception, a call into the guest, the caller's
/// memory) goes through the checked members here, so that no value of the wrong type, and no
/// address the store does not hold, enters it. Values read through store() are borrowed for this
/// host frame.
class HostContext
{
  public:
    /// @param store The store the host function was called in; must outlive the context.
    /// @param executor What executes the guest code the host function invokes; must outlive it too.
    /// @param callerInstance The module instance whose code called the host function; nullopt when
    ///                       the embedder called it directly.
    /// @param borrowed Where the exceptions the host borrows are pinned, which outlives the context; null for
    ///                 the innermost root scope, which the host call then opened for itself.
    /// Inline, as every host call with a context makes one.
    HostContext(Store& store,
                ICodeExecutor& executor,
                std::optional<uint32_t> callerInstance,
                BorrowedRoots* borrowed = nullptr) noexcept:
        _store { &store }, _executor { &executor }, _callerInstance { callerInstance }, _borrowed { borrowed }
    {
    }

    /// A context belongs to the one host call it was made for: neither copied nor moved, so that no
    /// copy outlives the call and writes to the store outside a counted host call (HostCallScope).
    HostContext(HostContext const&) = delete;
    HostContext(HostContext&&) = delete;
    HostContext& operator=(HostContext const&) = delete;
    HostContext& operator=(HostContext&&) = delete;
    ~HostContext() = default;

    /// The store, read-only; what is read through it is borrowed for this host frame.
    /// @return The store.
    [[nodiscard]] Store const& store() const noexcept;

    /// The module instance whose code called the host function: for a call through an import bound past its
    /// forwarder (Store::bindForwarder()), the importer, where an unbound one names the forwarder's instance.
    /// @return Its address; nullopt when no Wasm code called it: the embedder called the host function
    ///         directly, or it is a module's start function, which instantiation invokes.
    [[nodiscard]] std::optional<uint32_t> callerInstance() const noexcept;

    /// Invokes a function of the store, as the embedder would (invokeChecked()): re-entering the guest. A GC
    /// object crosses as a handle (D9): one among @p args is resolved once a paused collection is complete,
    /// and one among @p results is a handle in the innermost root scope (the host call's own, or one the
    /// host opened).
    /// @param function Its address.
    /// @param args Its arguments.
    /// @param results Receives its results; one slot per result.
    /// @return Nothing, or how it ended abruptly; HostFailure{ArgumentMismatch} when the function does
    ///         not exist, @p args are not of its params' types (a released or another store's handle
    ///         among them, without a mismatch) or @p results has the wrong size;
    ///         Trap{AllocationLimitExceeded} when its results need more handles than
    ///         StoreLimits::maxHostRoots allows.
    [[nodiscard]] std::expected<void, Abrupt> invoke(FuncAddr function,
                                                     std::span<Value const> args,
                                                     std::span<Value> results) noexcept;

    /// Allocates an exception the host function may throw by returning Thrown. Its address is
    /// borrowed for this host frame, as what is read through store() is: pinned for the host call (D9), or in
    /// the innermost root scope the host opened within it, so no collection under the host reclaims it
    /// meanwhile; a host that keeps it longer escapes it (markEscaped()).
    /// @param tag The tag it is thrown with.
    /// @param payload The values it carries, of the tag's params' types; a GC object as its handle.
    /// @return Its address; HostFailure{ArgumentMismatch} when the tag does not exist or a handle does not
    ///         resolve (no mismatch), or the payload is not of its params' types (the mismatch);
    ///         Trap{ExceptionLimitExceeded}
    ///         when the store's exceptions are at their limit.
    [[nodiscard]] std::expected<ExnAddr, Abrupt> addException(TagAddr tag,
                                                              std::vector<Value> payload) noexcept;

    /// Escapes the exception @p value refers to (Store::markEscaped()): what a host keeps past its
    /// frame, an exnref read through store() or returned by addException() or invoke(), it escapes,
    /// or a later sweep may reclaim it. Exnref arguments arrive escaped already. Any other value is
    /// left alone.
    /// @param value The value.
    void markEscaped(Value const& value) noexcept;

    /// The bytes of the caller's memory @p index, valid until the next grow or invoke: the host
    /// re-fetches them after either. A shared memory has no span, which would invite a data race with its
    /// other agents (D5): api::callerSharedMemory() hands it out.
    /// @param index The memory's index in the caller instance's memory index space.
    /// @return Its bytes; nullopt without a caller instance, when it has no memory @p index, or when that
    ///         memory is shared.
    [[nodiscard]] std::optional<std::span<std::byte>> callerMemory(uint32_t index) noexcept;

    /// The caller's shared memory @p index, the runtime's own: what api::callerSharedMemory() hands an
    /// embedder's host as an api::SharedMemory, whose accesses keep to the shared primitives (D5). It may
    /// keep it: the memory lives as long as its last holder.
    /// @param index The memory's index in the caller instance's memory index space.
    /// @return The memory; null without a caller instance, when it has no memory @p index, or when that
    ///         memory is unshared (callerMemory()).
    [[nodiscard]] std::shared_ptr<SharedLinearMemory> callerSharedLinearMemory(uint32_t index) const noexcept;

  private:
    friend class CallsInScope;

    /// Pins the exception @p exception for the host frame it is borrowed by (D9), so that a collection under
    /// the host does not reclaim it before the host throws or escapes it. Only under an embedder's host
    /// function: the component runtime's own hold no exception past what they hand on
    /// (HostOrigin::Component), as the sweep gate they did not hold off before collections ran under host
    /// functions.
    /// @return Whether it is kept: pinned, or needing no pin; false once StoreLimits::maxHostRoots are held.
    [[nodiscard]] bool pinBorrowed(ExnAddr exception);

    Store* _store;
    ICodeExecutor* _executor;
    std::optional<uint32_t> _callerInstance;
    BorrowedRoots* _borrowed; ///< Where pinBorrowed() pins; null for the innermost root scope. Non-owning.
};

/// Sets whether a host call's store takes calls into it (Store::callsIn()) for as long as it lives, and
/// restores what it found: closed around the generic call of a typed host function whose call settles nothing
/// (TypedHostFunction::call()), and opened again for a call back such a re-entry callable makes through its
/// context (execution::ReentryContext). Scopes nest on their stack in order. A fiber suspends only in a host
/// call whose store is open, and is resumed from one, so that what each scope restores is what it found.
class CallsInScope
{
  public:
    /// @param context The host call's context; its store must outlive the scope.
    /// @param callsIn Whether the store takes calls into it while the scope lives.
    CallsInScope(HostContext& context, CallsIn callsIn) noexcept:
        _store { context._store }, _found { context._store->_callsIn }
    {
        _store->_callsIn = callsIn;
    }

    ~CallsInScope() { _store->_callsIn = _found; }

    CallsInScope(CallsInScope const&) = delete;
    CallsInScope(CallsInScope&&) = delete;
    CallsInScope& operator=(CallsInScope const&) = delete;
    CallsInScope& operator=(CallsInScope&&) = delete;

  private:
    Store* _store;  ///< The store. Non-owning.
    CallsIn _found; ///< What the scope found, restored at its end.
};

/// Whether an invocation entered the guest.
enum class Entry : uint8_t
{
    Refused, ///< The invocation's own checks failed: no guest code ran.
    Entered, ///< The function ran, to completion or abruptly.
};

/// The outcome of invokeChecked().
struct InvocationResult
{
    Entry entry = Entry::Refused;        ///< Whether it entered the guest.
    std::expected<void, Abrupt> outcome; ///< Nothing, or how it ended abruptly or was refused.
    GrowthRecord refusedGrowth;          ///< The first refused grows of this invocation, its own.
};

/// The one checked entry into guest code: what the embedder, a host function (HostContext::invoke)
/// and every test harness call. It checks that the function exists, that @p args are of its params'
/// types (checkValues()) and that @p results has one slot per result, and only then invokes it within
/// an InvocationScope and a RefusalScope of its own: an outermost call starts a fresh step budget, a
/// nested one shares its caller's. A call that fails a check is HostFailure{ArgumentMismatch}, never a
/// failed precondition: no guest code runs. A call past StoreLimits::maxNestedInvocations enters and
/// traps with CallStackExhausted. A call made from a typed host function that settles nothing (a leaf, or a
/// re-entry callable outside its ReentryContext) is refused first, HostFailure{LeafReentry}, nothing run or
/// charged, on every engine: the compiled one has lent the budget to its generated code, and the generic host
/// path has closed the store to calls (Store::callsIn()).
/// @param store The store holding the function.
/// @param executor What executes it.
/// @param function Its address.
/// @param args Its arguments.
/// @param results Receives its results.
/// @return Whether it entered, its outcome, and its refused grows.
[[nodiscard]] InvocationResult invokeChecked(Store& store,
                                             ICodeExecutor& executor,
                                             FuncAddr function,
                                             std::span<Value const> const& args,
                                             std::span<Value> const& results) noexcept;

/// Checks how a host function ended abruptly: a Thrown must be of an exception the store holds
/// (Store::isLiveException()), or a handler would read a forged one.
/// @param store The store it was called in.
/// @param abrupt How it ended.
/// @return @p abrupt; or HostFailure{ResultMismatch}, without a mismatch, for a Thrown of an exception the
///         store does not hold.
[[nodiscard]] Abrupt checkHostAbrupt(Store const& store, Abrupt abrupt) noexcept;

/// Checks what a host function of @p type ended with: results of its result types (checkValues(),
/// their count included), or a Thrown of an exception the store holds (Store::isLiveException()).
/// @param store The store it was called in.
/// @param type Its type, in store form.
/// @param outcome What it returned.
/// @param results The results it left.
/// @return @p outcome when it is valid; HostFailure{ResultMismatch} with the first mismatch when a
///         result is not of its type, and without one when it threw an exception the store does not
///         hold.
[[nodiscard]] std::expected<void, Abrupt> checkHostOutcome(Store const& store,
                                                           binary::FuncType const& type,
                                                           std::expected<void, Abrupt> const& outcome,
                                                           std::span<Value const> results) noexcept;

namespace testing
{
    struct ComponentOriginAccess;
} // namespace testing

/// The key to a host function of HostOrigin::Component (makeHostFunction(), IHostFunction's constructor), a
/// passkey: an embedder's host function so labelled would let an exception sweep run while its locals hold
/// exnrefs the store's roots do not reach. Only the component runtime makes one; until its first host
/// function lands (P12 Task 4), the tests do, through testing::ComponentOriginAccess, in a header no
/// installation ships (runtime/testing/ComponentOrigin.hpp).
class ComponentOriginKey
{
  private:
    friend struct testing::ComponentOriginAccess;

    ComponentOriginKey() noexcept = default;
};

struct TypedHostRecord;

/// A host function's implementation.
class IHostFunction
{
  public:
    virtual ~IHostFunction() = default;

    /// Who defined it: fixed at construction.
    /// @return Its origin; HostOrigin::Embedder for every host function an embedder makes.
    [[nodiscard]] HostOrigin origin() const noexcept { return _origin; }

    /// Runs the host function: reads @p args, writes @p results, or ends abruptly. It must not throw,
    /// and may be re-entered through @p context.
    ///
    /// @p results arrives holding the default value of each result type. What the function leaves
    /// there is checked (checkHostOutcome()): a result not of its type is a HostFailure{ResultMismatch}.
    /// A Thrown of an exception the store holds (one a guest function it invoked threw, or one it
    /// allocated with HostContext::addException) is thrown on in its Wasm caller, whose handlers may
    /// catch it; any other Abrupt passes through unchanged.
    /// @param context Its store and caller, for this call.
    /// @param args Its arguments, of its params' types.
    /// @param results Its results.
    /// @return Nothing, or how it ended abruptly.
    [[nodiscard]] virtual std::expected<void, Abrupt> call(HostContext& context,
                                                           std::span<Value const> args,
                                                           std::span<Value> results) noexcept = 0;

    /// What compiled code calls natively for this function when it is added under @p type
    /// (docs/design/typed-host-functions.md): a typed host function's record, for its own type alone.
    /// @param type The type it is added under.
    /// @return Its record; null for every other host function, and for another type.
    [[nodiscard]] virtual TypedHostRecord const* typedRecord(binary::FuncType const& type) const noexcept
    {
        std::ignore = type;
        return nullptr;
    }

    /// The context slot it reads or writes, for the component runtime's `context.get` and `context.set`
    /// (makeContextSlotFunction()): every engine then makes the access itself (callContextSlot()) in place of
    /// a host call, with no poll and no frame.
    /// @return The access; nullopt for every other host function.
    [[nodiscard]] virtual std::optional<ContextSlotAccess> contextSlot() const noexcept
    {
        return std::nullopt;
    }

  protected:
    /// An embedder's host function.
    IHostFunction() noexcept = default;

    /// The component runtime's own host function (HostOrigin::Component).
    /// @param key The passkey only the component runtime makes.
    explicit IHostFunction([[maybe_unused]] ComponentOriginKey key) noexcept:
        _origin { HostOrigin::Component }
    {
    }

    IHostFunction(IHostFunction const&) = default;
    IHostFunction(IHostFunction&&) = default;
    IHostFunction& operator=(IHostFunction const&) = default;
    IHostFunction& operator=(IHostFunction&&) = default;

  private:
    HostOrigin _origin = HostOrigin::Embedder; ///< Who defined it.
};

/// A callable that may implement a host function: invoked as IHostFunction::call is, and noexcept.
template <typename F>
concept HostCallable = std::is_nothrow_invocable_r_v<std::expected<void, Abrupt>,
                                                     F&,
                                                     HostContext&,
                                                     std::span<Value const>,
                                                     std::span<Value>>;

/// An IHostFunction that calls a HostCallable.
template <HostCallable F>
class CallableHostFunction final: public IHostFunction
{
  public:
    /// An embedder's host function.
    /// @param function The callable.
    explicit CallableHostFunction(F function): _function { std::move(function) } {}

    /// The component runtime's own host function (HostOrigin::Component).
    /// @param function The callable.
    /// @param key The passkey only the component runtime makes.
    CallableHostFunction(F function, ComponentOriginKey key):
        IHostFunction { key }, _function { std::move(function) }
    {
    }

    /// Calls the callable.
    [[nodiscard]] std::expected<void, Abrupt> call(HostContext& context,
                                                   std::span<Value const> args,
                                                   std::span<Value> results) noexcept override
    {
        return _function(context, args, results);
    }

  private:
    F _function;
};

/// Makes a host function of a noexcept callable.
/// @param function The callable.
/// @return The host function, to add to a store (Store::addHostFunction()).
/// @throws std::bad_alloc When the host has no memory for it; and whatever moving @p function throws.
template <HostCallable F>
[[nodiscard]] std::shared_ptr<IHostFunction> makeHostFunction(F function)
{
    return std::make_shared<CallableHostFunction<F>>(std::move(function));
}

/// Makes the component runtime's own host function (HostOrigin::Component) of a noexcept callable.
/// @param function The callable.
/// @param key The passkey only the component runtime makes.
/// @return The host function, to add to a store (Store::addHostFunction()).
/// @throws std::bad_alloc When the host has no memory for it; and whatever moving @p function throws.
template <HostCallable F>
[[nodiscard]] std::shared_ptr<IHostFunction> makeHostFunction(F function, ComponentOriginKey key)
{
    return std::make_shared<CallableHostFunction<F>>(std::move(function), key);
}

} // namespace isoline::runtime
