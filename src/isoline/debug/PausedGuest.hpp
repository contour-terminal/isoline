// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <thread>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::api
{
class Module;
class Store;
} // namespace isoline::api

namespace isoline::runtime
{
class IDebuggedInvocation;
class Store;
} // namespace isoline::runtime

namespace isoline::debug
{

namespace testing
{
    struct DebuggerAccess;
}

namespace detail
{
    class BreakpointTable;
} // namespace detail

/// Why the guest is paused. Of several reasons at one instruction, the first of Breakpoint, Throw, Entry,
/// Step and Pause is given, and there is one stop; the next is given only where the handler answers by
/// ResumeKind::Proceed. So what the client asked for at the instruction itself comes before what is true of
/// it only because the guest came there. A Trap is a stop of its own, after the instruction began.
enum class StopReason : uint8_t
{
    Breakpoint, ///< A breakpoint is set at the instruction.
    Step,       ///< The step the last stop asked for ended.
    Pause,      ///< Debugger::requestPause() asked for it.
    Entry,      ///< The first instruction of an outermost call (DebuggerOptions::entry).
    /// The guest trapped (DebuggerOptions::traps), and its frames still stand: PausedGuest::trap() says how,
    /// and the newest frame is at the instruction that trapped, or that called the host function that did.
    /// What the instruction did before it trapped is done.
    ///
    /// Whatever the handler answers, the trap ends the call into the guest it arose in. The answer says how
    /// the guest goes on after it, where a host function made that call and does not pass the trap on: a step
    /// stops in the nearest guest frame that goes on, or, stepping in, in what that host function calls next,
    /// and ResumeKind::Continue ends a step in progress, which Proceed keeps. ResumeKind::Terminate ends the
    /// outermost call with Trap{Interrupted}, also where a host function goes on or the trap was that call's
    /// own.
    ///
    /// A trap is reported once, in the guest call it arose in, and not again as the host functions between
    /// pass it on. One that arises after the guest that called such a function went on is another. But
    /// where such a function does not pass it on and ends in another trap, of its own or of an interrupt or
    /// limit met as it returns, that one is taken for the first and not reported: the call may end with
    /// another trap than the last reported. Nor is a trap reported that refuses a call before its first
    /// frame, for want of steps or stack or by an interrupt: there is no guest to show.
    /// ResumeKind::Terminate's is not reported; an interrupt's and an exhausted limit's are. The guest can be
    /// called there too (PausedGuest::call()), also where its steps are used up; once it was interrupted, or
    /// its stack is used up, such a call traps as well.
    ///
    /// Where the function that trapped was tail-calling, its frame is gone, and the newest left stands at the
    /// call it was made by; likewise where an interrupt ends the guest as an exception unwinds its frames.
    /// The locals of every frame can be read, and the operands of every frame but the one whose
    /// instruction trapped or that had caught the exception (PausedGuest::operands()).
    Trap,
    /// The guest is before a throw or a throw_ref that throws an exception (DebuggerOptions::throws), and
    /// nothing is unwound yet: PausedGuest::thrown() and thrownPayload() say what. It goes on as from a
    /// breakpoint. A throw_ref of null traps instead, and an exception a host function throws is not
    /// reported.
    Throw,
};

/// What a frame of the call stack runs.
enum class FrameKind : uint8_t
{
    Wasm, ///< A function of the guest.
    Host, ///< A host function that called the guest again.
};

/// An instruction that throws an exception.
enum class ThrowInstruction : uint8_t
{
    Throw,    ///< throw, which makes a new one.
    ThrowRef, ///< throw_ref, which throws one that was caught on, as the clean-up of a try block does.
};

/// What a guest at a StopReason::Throw is about to throw.
struct ThrownException
{
    ThrowInstruction instruction = ThrowInstruction::Throw; ///< What throws it.
    /// The exception's tag, which compares with api::Tag::address() of a tag of the debugger's store
    /// (PausedGuest::tag()), whichever module imports or exports it.
    runtime::TagAddr tag = 0;

    /// Equal when both are.
    bool operator==(ThrownException const&) const = default;
};

/// One frame of a paused guest.
struct FrameInfo
{
    FrameKind kind = FrameKind::Wasm; ///< What it runs. Of a host frame nothing else is known.
    /// The instance whose function it runs, by a number that tells the instances of a store apart.
    /// PausedGuest::moduleOf() gives its module.
    uint32_t instance = 0;
    /// The instruction it stands at, in its instance's module: in the newest frame the one the guest stopped
    /// before, or that trapped (StopReason::Trap), in every other the call it is in. Below a frame that
    /// tail-called, it is the call that frame was entered by.
    CodeLocation location {};

    /// Equal when all are.
    bool operator==(FrameInfo const&) const = default;
};

/// A paused guest's reference to an exception, lent to the client: the guest's own lifetime of the exception
/// goes on as if nobody looked, so that looking never makes a later throw exceed
/// StoreLimits::maxExceptions. PausedGuest::exception() shows what is in it.
///
/// It is good until the guest is called, the store collects its garbage, or IDebugHandler::onStop() returns,
/// whichever is first. After that it is refused (DebugError::Expired), never taken for another exception, and
/// the client reads it again from where it was. Reading and writing through PausedGuest ends no loan. It
/// cannot be written to the guest nor passed to it.
class BorrowedException
{
  public:
    /// Equal when they name one exception and were lent for the same time.
    [[nodiscard]] bool operator==(BorrowedException const&) const = default;

  private:
    friend class PausedGuest;

    /// For how long it is good: as long as none of these changes. No two stores have the same, ever.
    struct Loan
    {
        uint64_t store = 0;       ///< The store's serial number (api::StoreId).
        uint64_t period = 0;      ///< The debugger's count of stops reported and of calls into the guest.
        uint64_t collections = 0; ///< The store's count of collections, after which an address may be reused.

        bool operator==(Loan const&) const = default;
    };

    BorrowedException(Loan const& loan, runtime::ExnAddr address) noexcept:
        _loan { loan }, _address { address }
    {
    }

    Loan _loan;
    runtime::ExnAddr _address;
};

/// A value of a paused guest. A number, a vector, a null, an i31, a function or a host's reference is itself.
///
/// A struct or an array is a handle, as api::Store hands them out: it ends with the api::RootScope it was
/// read in, at the latest as IDebugHandler::onStop() returns. Used after that it is refused, with
/// DebugError::Expired here and api::RefError::Released by the store. To look at an object again at a later
/// stop, read it again from where it was; to keep it, api::Store::own() it, which keeps it alive for the
/// guest too. An exception is lent.
using DebugValue = std::variant<api::Value, BorrowedException>;

/// What is in an exception.
struct ExceptionInfo
{
    /// Its tag, which compares with api::Tag::address() of a tag of the debugger's store.
    runtime::TagAddr tag = 0;
    std::vector<DebugValue> payload {}; ///< The values it carries, of the tag's parameters' types.
};

/// The function of a module that a reference leads to (PausedGuest::definitionOf()).
struct FunctionDefinition
{
    uint32_t instance = 0; ///< The instance whose module defines it, as FrameInfo::instance.
    uint32_t function = 0; ///< Its index in that module, the imported functions first.

    /// Equal when both are.
    bool operator==(FunctionDefinition const&) const = default;
};

/// Why a paused guest was not read or written; nothing was changed.
enum class DebugError : uint8_t
{
    NoSuchFrame,    ///< The call stack has no such frame, or it is a host function's, which has no values.
    NoSuchLocal,    ///< The frame's function has no such local.
    NoSuchInstance, ///< The store has no such instance.
    /// The instance has no such function, global, table, memory or tag; or no module defines the function, as
    /// it is a host's (PausedGuest::definitionOf()).
    NoSuchEntity,
    /// The value is not of the type of what it was to be written to, or the reference names no struct, array
    /// or function, as the read needs one.
    TypeMismatch,
    /// The reference is another store's, or names nothing in this one; or it was to be written and names an
    /// exception, which is only lent.
    ForeignReference,
    Immutable, ///< The global is constant.
    /// The table or the array has no such element, the struct no such field, or the memory not all of the
    /// bytes.
    OutOfBounds,
    Expired, ///< The handle was released, or the exception's loan ended: read it again.
    /// What was read holds more objects than StoreLimits::maxHostRoots leaves handles for. An api::RootScope
    /// around some of the reading releases its handles before the stop ends.
    HostRootLimit,
    /// The guest has none to show here: the operands of an instruction that trapped, or an exception where it
    /// is not at a StopReason::Throw.
    NotOffered,
};

/// Which thread of the guest stopped (PausedGuest::thread()).
enum class StoppedThread : uint8_t
{
    First, ///< The one that is debugged (Debugger): the only one, except in a component store.
    /// Another one of a component store, which runs guest code beside the first. It stops for
    /// StopReason::Pause and StopReason::Trap alone, and a step asked for there is ResumeKind::Continue.
    Another,
};

/// Why a call of the paused guest was refused, beside what a call of any guest may end with.
enum class CallRefusal : uint8_t
{
    None, ///< It was not.
    /// It would have waited: for the host, for another thread of a component, or in an atomic wait that may
    /// not park. It ended there. What it did until then stays done, a call of the host it began included,
    /// which may go on: its result is dropped, and nothing of it reaches the guest's memory
    /// (PausedGuest::call()).
    WouldWait,
    OtherThread, ///< It was not made on the thread that runs the guest: nothing was called.
};

/// How a call of the paused guest failed (PausedGuest::call()).
struct GuestCallError: api::CallError
{
    /// Whether it was refused; its detail is then Trap{WaitNotAllowed}.
    CallRefusal refusal = CallRefusal::None;
};

/// How long a call of the paused guest may run (PausedGuest::call()).
struct StepBudget
{
    /// The steps it may take, as StoreLimits::maxSteps counts them, which is also the most it gets. None ends
    /// it before its first instruction.
    uint64_t steps = 0;
};

/// The guest while it is paused, as a debugger's client sees it.
///
/// It is valid only until the IDebugHandler::onStop() it was given to returns, and used only on that thread
/// or while that thread waits.
///
/// A frame is named by its place in frames(), and an instance by FrameInfo::instance. Reading changes nothing
/// the guest can notice: neither its steps, nor its limits, nor what a collection of garbage keeps once the
/// stop is over. A read that is refused leaves the rest readable; running out of memory terminates.
class PausedGuest
{
  public:
    PausedGuest(PausedGuest const&) = delete;
    PausedGuest(PausedGuest&&) = delete;
    PausedGuest& operator=(PausedGuest const&) = delete;
    PausedGuest& operator=(PausedGuest&&) = delete;
    ~PausedGuest() = default;

    /// Why it is paused.
    /// @return The reason.
    [[nodiscard]] StopReason reason() const noexcept { return _cause.reason; }

    /// Whether this stop answers a Debugger::requestPause(), as the first behind it: whatever its reason is,
    /// no StopReason::Pause follows, unless the handler returns ResumeKind::Proceed. So a client that would
    /// have the guest go on by itself here, as within a step of its own making, shows the stop instead.
    /// @return Whether it does; always for StopReason::Pause.
    [[nodiscard]] bool answersPauseRequest() const noexcept
    {
        return _cause.pauseRequest == PauseRequest::Answered;
    }

    /// Which thread of the guest stopped: frames() is that one's stack.
    /// @return The first, except in a component store of several.
    [[nodiscard]] StoppedThread thread() const noexcept { return _cause.thread; }

    /// The breakpoint it stopped at.
    /// @return For StopReason::Breakpoint, the one set first of those at the instruction, and the next each
    ///         time the handler answers by ResumeKind::Proceed; none for any other reason.
    [[nodiscard]] std::optional<BreakpointId> breakpoint() const noexcept { return _cause.breakpoint; }

    /// How it trapped.
    /// @return For StopReason::Trap, the trap; none for any other reason.
    [[nodiscard]] std::optional<runtime::Trap> trap() const noexcept { return _cause.trap; }

    /// What it is about to throw.
    /// @return For StopReason::Throw, the exception; none for any other reason.
    [[nodiscard]] std::optional<ThrownException> thrown() const noexcept { return _cause.thrown; }

    /// The call stack of the thread that stopped, over every call into the guest in progress on it: a host
    /// function that called the guest again is one host frame between its caller's frames and its callee's.
    /// The frame of a function that tail-called is gone, also where it tail-called the host function. It is
    /// put together at the first call, so a client that does not ask pays nothing for a deep stack; running
    /// out of memory terminates.
    ///
    /// The newest is a function of the guest, except at a StopReason::Trap whose call into the guest has no
    /// frame left, its last having made the tail call that trapped: the list then begins with the host frame
    /// below it, or is empty where the embedder made that call.
    /// @return The frames, the newest first, valid as long as this is.
    [[nodiscard]] std::span<FrameInfo const> frames() const noexcept;

    /// The module a frame's instance is of. Copies of a module share their code, so a client finds which of
    /// its modules it is by comparing api::Module::code().
    /// @param frame One of frames().
    /// @return The module, valid as long as the store lives, and longer as a copy; null for a host frame.
    [[nodiscard]] api::Module const* moduleOf(FrameInfo const& frame) const noexcept;

    /// The module of an instance, such as one that definitionOf() gives.
    /// @param instance The instance.
    /// @return The module, valid as moduleOf() of a frame; null where the store has no such instance.
    [[nodiscard]] api::Module const* moduleOf(uint32_t instance) const noexcept;

    /// Where the body of a frame's function is, without a debug::CodeMap of the whole module.
    /// @param frame The frame.
    /// @return Its bytes, as CodeMap::bodyOf(); NoSuchFrame, also for a host frame.
    [[nodiscard]] std::expected<OffsetRange, DebugError> bodyOf(uint32_t frame) const;

    /// The values the exception it is about to throw carries, beside thrown().
    /// @return Them, of the tag's parameters' types; NotOffered for any reason but StopReason::Throw;
    ///         HostRootLimit.
    [[nodiscard]] std::expected<std::vector<DebugValue>, DebugError> thrownPayload();

    /// A frame's locals, the parameters first. A local of a reference type without null that the function has
    /// not set yet, which its code cannot read, is shown as null.
    /// @param frame The frame.
    /// @return Them; NoSuchFrame, also for a host frame; HostRootLimit.
    [[nodiscard]] std::expected<std::vector<DebugValue>, DebugError> locals(uint32_t frame);

    /// A frame's operand stack: before the instruction it stopped at in the newest, below the arguments of
    /// the call it is in in every other.
    /// @param frame The frame.
    /// @return Them, the bottom first; NoSuchFrame, also for a host frame; HostRootLimit; NotOffered at a
    ///         StopReason::Trap for the newest frame, whose instruction may have used them. Where that
    ///         instruction's own frame is gone (StopReason::Trap), the newest left has them as every other
    ///         frame does, unless it had caught the exception.
    [[nodiscard]] std::expected<std::vector<DebugValue>, DebugError> operands(uint32_t frame);

    /// Sets a local of a frame, which the frame's code reads from then on. A copy of it already on the
    /// operand stack stays as it is.
    /// @param frame The frame.
    /// @param local The local, the parameters first.
    /// @param value Its value, of the local's type; an object as its handle; no exception but null.
    /// @return Nothing; NoSuchFrame, also for a host frame; NoSuchLocal, TypeMismatch, ForeignReference or
    ///         Expired.
    [[nodiscard]] std::expected<void, DebugError> setLocal(uint32_t frame, uint32_t local, api::Value value);

    /// The value of a global, exported or not.
    /// @param instance The instance.
    /// @param index The global, by its index in the instance's module, the imported ones first.
    /// @return It; NoSuchInstance, NoSuchEntity or HostRootLimit.
    [[nodiscard]] std::expected<DebugValue, DebugError> global(uint32_t instance, uint32_t index);

    /// Sets a global, exported or not.
    /// @param instance The instance.
    /// @param index The global, as for global().
    /// @param value Its value, of the global's type; an object as its handle; no exception but null.
    /// @return Nothing; NoSuchInstance, NoSuchEntity, Immutable, TypeMismatch, ForeignReference or Expired.
    [[nodiscard]] std::expected<void, DebugError> setGlobal(uint32_t instance,
                                                            uint32_t index,
                                                            api::Value value);

    /// How many elements a table has now.
    /// @param instance The instance.
    /// @param index The table, by its index in the instance's module, the imported ones first.
    /// @return Their count; NoSuchInstance or NoSuchEntity.
    [[nodiscard]] std::expected<uint64_t, DebugError> tableSize(uint32_t instance, uint32_t index);

    /// An element of a table.
    /// @param instance The instance.
    /// @param index The table, as for tableSize().
    /// @param at The element.
    /// @return It, a reference; NoSuchInstance, NoSuchEntity, OutOfBounds or HostRootLimit.
    [[nodiscard]] std::expected<DebugValue, DebugError> tableElement(uint32_t instance,
                                                                     uint32_t index,
                                                                     uint64_t at);

    /// Sets an element of a table.
    /// @param instance The instance.
    /// @param index The table, as for tableSize().
    /// @param at The element.
    /// @param value Its value, of the table's element type; an object as its handle; no exception but null.
    /// @return Nothing; NoSuchInstance, NoSuchEntity, OutOfBounds, TypeMismatch, ForeignReference or Expired.
    [[nodiscard]] std::expected<void, DebugError> setTableElement(uint32_t instance,
                                                                  uint32_t index,
                                                                  uint64_t at,
                                                                  api::Ref value);

    /// How many bytes a memory has now.
    /// @param instance The instance.
    /// @param index The memory, by its index in the instance's module, the imported ones first.
    /// @return Its size in bytes; NoSuchInstance or NoSuchEntity.
    [[nodiscard]] std::expected<uint64_t, DebugError> memorySize(uint32_t instance, uint32_t index);

    /// Copies bytes out of a memory. Those of a shared memory that other threads write meanwhile may be old
    /// or new, byte by byte.
    /// @param instance The instance.
    /// @param index The memory, as for memorySize().
    /// @param at The first byte's address.
    /// @param into Receives the bytes, as many as it has; none reads nothing, at any address.
    /// @return Nothing; NoSuchInstance, NoSuchEntity, or OutOfBounds, which reads nothing, where the memory
    ///         has not all of them.
    [[nodiscard]] std::expected<void, DebugError> readMemory(uint32_t instance,
                                                             uint32_t index,
                                                             uint64_t at,
                                                             std::span<std::byte> into);

    /// Copies bytes into a memory.
    /// @param instance The instance.
    /// @param index The memory, as for memorySize().
    /// @param at The first byte's address.
    /// @param from The bytes; none writes nothing, at any address.
    /// @return Nothing; NoSuchInstance, NoSuchEntity, or OutOfBounds, which writes nothing, where the memory
    ///         has not all of them.
    [[nodiscard]] std::expected<void, DebugError> writeMemory(uint32_t instance,
                                                              uint32_t index,
                                                              uint64_t at,
                                                              std::span<std::byte const> from);

    /// What is in an exception.
    /// @param borrowed An exception this gave.
    /// @return It; Expired once its loan ended; HostRootLimit.
    [[nodiscard]] std::expected<ExceptionInfo, DebugError> exception(BorrowedException const& borrowed);

    /// A field of a struct, a packed one zero-extended.
    /// @param object A handle to the struct.
    /// @param field The field's index.
    /// @return Its value; TypeMismatch where @p object names no struct, OutOfBounds past its fields, Expired,
    ///         ForeignReference or HostRootLimit.
    [[nodiscard]] std::expected<DebugValue, DebugError> structField(api::Ref const& object, uint32_t field);

    /// How many elements an array has.
    /// @param array A handle to the array.
    /// @return Their count; TypeMismatch where @p array names no array, Expired or ForeignReference.
    [[nodiscard]] std::expected<uint32_t, DebugError> arrayLength(api::Ref const& array);

    /// An element of an array, a packed one zero-extended.
    /// @param array A handle to the array.
    /// @param at The element.
    /// @return Its value; refused as arrayLength() refuses, OutOfBounds past its elements, or HostRootLimit.
    [[nodiscard]] std::expected<DebugValue, DebugError> arrayElement(api::Ref const& array, uint32_t at);

    /// A function, exported or not, to call().
    /// @param instance The instance.
    /// @param index The function, by its index in the instance's module, the imported ones first.
    /// @return It; NoSuchInstance or NoSuchEntity.
    [[nodiscard]] std::expected<api::Function, DebugError> function(uint32_t instance, uint32_t index);

    /// Which function a reference leads to, such as an element of a table: the opposite of function(). An
    /// imported function is that of the instance that defines it.
    /// @param function The reference.
    /// @return Its instance and index, whose code CodeMap::bodyOf() finds; TypeMismatch for null and for a
    ///         reference to anything else, ForeignReference where the store has no such function, or
    ///         NoSuchEntity for a host's, which no module defines.
    [[nodiscard]] std::expected<FunctionDefinition, DebugError> definitionOf(api::Ref const& function);

    /// A tag, exported or not, whose address() compares with the tag of an exception (ThrownException::tag,
    /// ExceptionInfo::tag), and whose type() has the types of the values it carries.
    /// @param instance The instance.
    /// @param index The tag, by its index in the instance's module, the imported ones first.
    /// @return It, valid as long as the store lives; NoSuchInstance or NoSuchEntity.
    [[nodiscard]] std::expected<api::Tag, DebugError> tag(uint32_t instance, uint32_t index);

    /// Calls a function while the guest is paused, at any stop, to format a value or evaluate an expression.
    /// It stops nowhere (IDebugHandler::onStop()), and however it ends, the paused guest goes on as answered.
    ///
    /// It has a step budget of its own, and the guest's count is afterwards as before. It shares the paused
    /// guest's other limits: the call depth, the stack, the memory, the GC heap, the exceptions
    /// (StoreLimits::maxExceptions) and the handles (StoreLimits::maxHostRoots). An exception that the code
    /// called passes to a host function stays alive as long as the store, as in any code of the guest. What
    /// the call changes, it changes for the guest: globals, tables, memories and objects.
    ///
    /// So after it, whether it succeeded or not:
    /// - the frames and their positions are as before, and frames() need not be asked again;
    /// - a handle of an object is good, and names the same object, whose fields may have changed;
    /// - every BorrowedException read before is refused;
    /// - a number read before from a global, a table, a memory or an object, and any view of a memory's bytes
    ///   the store gave, is to be read again. Locals and operands are still what they were.
    ///
    /// Only the thread that runs the guest may call it, within IDebugHandler::onStop(); another is refused
    /// (CallRefusal::OtherThread). A call may not wait (CallRefusal::WouldWait), as a function of a component
    /// does that sleeps, reads or writes: the thread it would suspend is the one that is stopped, and the
    /// store's other threads stay where they are. A trap of the component model ends the call alone, too: the
    /// component store is afterwards no more locked down than before.
    ///
    /// Where such a call fails, what it had begun and not finished is ended with it: the threads it made, its
    /// reads and writes of streams and futures, and its interest in the calls of the host and of other
    /// instances it made, which may themselves go on. So nothing of it changes the guest later. What it had
    /// changed by then stays: memory, bytes it took from a stream, handles it holds, and that a stream it
    /// read from is in no waitable set any more, where it had put it into one of its own. A call that a host
    /// function makes within another is a part of that one: it ends with it, and the outer one alone says
    /// CallRefusal::WouldWait.
    ///
    /// An object among the results or in an uncaught exception's payload is a handle in the innermost
    /// api::RootScope, as DebugValue says: a client that evaluates much at one stop opens a scope around each
    /// call. An exception there is not kept alive: borrow() makes its api::Ref one to look into, and the
    /// api::Ref itself is neither to be kept nor given to the store, where nothing refuses it once it is
    /// stale.
    /// @param function The function, of this guest's store.
    /// @param args Its arguments, an object as its handle. An exception is refused.
    /// @param results Receives its results; one slot per result.
    /// @param budget How long it may run.
    /// @return Nothing, or how it failed, as api::Store::call() says, or that it was refused
    ///         (GuestCallError::refusal). api::UncaughtException has the tag and
    ///         the payload of an exception nothing in the call caught. Trap{StepLimitExceeded} is the
    ///         budget's end, Trap{Interrupted} an interrupt, which ends the guest too, at its next poll. A
    ///         mismatch of MismatchKind::ForeignReference is an argument that is an exception or a released
    ///         handle. Trap{AllocationLimitExceeded} is also what a call gives that ran, with all it changed,
    ///         but whose results or payload hold more objects than there are handles left; those taken before
    ///         the last end with the innermost api::RootScope.
    [[nodiscard]] std::expected<void, GuestCallError> call(api::Function const& function,
                                                           std::span<api::Value const> args,
                                                           std::span<api::Value> results,
                                                           StepBudget budget);

    /// An exception the last call() gave, among its results or in the payload of the exception it ended with,
    /// as one to look into by exception().
    /// @param given The reference it gave.
    /// @return It, lent; Expired for any other reference, and once the loan ended (BorrowedException).
    [[nodiscard]] std::expected<BorrowedException, DebugError> borrow(api::Ref const& given) const;

    /// The guest's store, for what this does not offer: setting the fields and elements of a GC object
    /// (api::Store::structSet(), arraySet()), new objects to write to the guest, and an api::RootScope around
    /// some of the reading.
    ///
    /// To call the guest, use call(), not the store. A call through the store, or an instantiation, stops
    /// nowhere either and ends the loans, but its steps are charged to the paused call, which they may end,
    /// and every exception it returns stays alive as long as the store. Nor should the client read the
    /// guest's globals and tables through it, which keeps every exception they hold alive as long as the
    /// store (api::Store::globalValue(), tableGet()); global() and tableElement() do not. Fields and elements
    /// are read by structField() and arrayElement(): the store gives an exception one holds as a plain
    /// api::Ref, which cannot be looked into, and which nothing refuses once it is stale. It must not be
    /// written to an object.
    ///
    /// The client must not destroy the store.
    /// @return The store.
    [[nodiscard]] api::Store& store() noexcept { return *_store; }

  private:
    friend class Debugger;
    friend struct testing::DebuggerAccess;

    /// A frame of the guest, as its invocation names it.
    struct WasmFrame
    {
        runtime::IDebuggedInvocation* invocation = nullptr; ///< The invocation it is of.
        uint32_t frame = 0;                                 ///< Its place there, the newest 0.
    };

    /// Whether a stop answers a request to pause.
    enum class PauseRequest : uint8_t
    {
        None,
        Answered,
    };

    /// Why it is paused, and what is known of that reason.
    struct Cause
    {
        StopReason reason = StopReason::Breakpoint;
        StoppedThread thread = StoppedThread::First;    ///< thread().
        std::optional<BreakpointId> breakpoint {};      ///< breakpoint().
        std::optional<runtime::Trap> trap {};           ///< trap().
        std::optional<ThrownException> thrown {};       ///< thrown().
        PauseRequest pauseRequest = PauseRequest::None; ///< answersPauseRequest().
    };

    /// A stopped guest.
    /// @param cause Why.
    /// @param invocations The invocations in progress, the stopped one first; must outlive this.
    /// @param table What names their positions; must outlive this.
    /// @param store The guest's store; must outlive this.
    /// @param period What counts the stops and the calls into the guest (BorrowedException); must outlive
    ///        this.
    PausedGuest(Cause const& cause,
                std::span<runtime::IDebuggedInvocation* const> invocations,
                detail::BreakpointTable const& table,
                api::Store& store,
                uint64_t& period) noexcept:
        _cause { cause },
        _invocations { invocations },
        _table { &table },
        _store { &store },
        _period { &period },
        _runsOn { std::this_thread::get_id() }
    {
    }

    /// The store proper, once a paused collection is complete: what every read of the heap or of a frame's
    /// values, and every handle made or resolved, comes after.
    [[nodiscard]] runtime::Store& settledStore();

    /// The frame @p frame of frames(), without listing them; NoSuchFrame where there is none or it is a host
    /// frame.
    [[nodiscard]] std::expected<WasmFrame, DebugError> wasmFrame(uint32_t frame) const;

    /// @p values, in store form, as the client gets them: an object as a handle in the innermost root scope,
    /// an exception lent. The store must be settled (settledStore()).
    /// @return Them; HostRootLimit, with no handle taken, where the handles left are too few.
    [[nodiscard]] std::expected<std::vector<DebugValue>, DebugError> present(
        std::span<runtime::Value const> values);

    /// present() of one value.
    [[nodiscard]] std::expected<DebugValue, DebugError> present(runtime::Value const& value);

    /// @p value, an object in it a handle already, as the client gets it: an exception lent from now on. The
    /// store must be settled (settledStore()).
    [[nodiscard]] DebugValue lent(api::Value const& value) const;

    /// @p value from the client in store form, checked to be of @p type, which is in store form.
    /// @return It; TypeMismatch, ForeignReference or Expired.
    [[nodiscard]] std::expected<runtime::Value, DebugError> storable(api::Value value,
                                                                     binary::ValueType const& type);

    /// Why the store refused @p value for something of @p type (storable()).
    [[nodiscard]] DebugError refusalOf(api::Value const& value, binary::ValueType const& type);

    /// What an exception read now is lent for.
    [[nodiscard]] BorrowedException::Loan currentLoan() const;

    Cause _cause;
    std::span<runtime::IDebuggedInvocation* const> _invocations;
    detail::BreakpointTable const* _table;
    api::Store* _store;
    uint64_t* _period;
    std::thread::id _runsOn;                ///< The thread that runs the guest, which alone may call it.
    mutable std::vector<FrameInfo> _frames; ///< frames(), once asked for; empty before.
    std::vector<BorrowedException> _given;  ///< The exceptions the last call() gave.
};

} // namespace isoline::debug
