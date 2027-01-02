// SPDX-License-Identifier: Apache-2.0
#include <isoline/reference/ReferenceInterpreter.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/reference/Aggregates.hpp>
#include <isoline/reference/Atomics.hpp>
#include <isoline/reference/Numerics.hpp>
#include <isoline/reference/Simd.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/ConstantExpression.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::reference
{

namespace
{
    using binary::AddressType;
    using binary::CatchClause;
    using binary::copyCountType;
    using binary::Extension;
    using binary::Instruction;
    using binary::MemoryAccess;
    using binary::MemoryAccessKind;
    using binary::Opcode;
    using binary::ValueKind;
    using binary::VectorShape;
    using runtime::Abrupt;
    using runtime::AtomicMemory;
    using runtime::atomicMemoryOf;
    using runtime::AtomicOperands;
    using runtime::checkAtomicAddress;
    using runtime::constantOf;
    using runtime::DebugPosition;
    using runtime::ExnAddr;
    using runtime::F32;
    using runtime::F64;
    using runtime::fits;
    using runtime::FuncAddr;
    using runtime::FunctionInstance;
    using runtime::functionReference;
    using runtime::I32;
    using runtime::I64;
    using runtime::ModuleInstance;
    using runtime::nullOf;
    using runtime::PollSite;
    using runtime::readSharedBytes;
    using runtime::Ref;
    using runtime::RefKind;
    using runtime::Store;
    using runtime::TagAddr;
    using runtime::Thrown;
    using runtime::Trap;
    using runtime::trap;
    using runtime::TrapCode;
    using runtime::V128;
    using runtime::Value;
    using runtime::writeSharedBytes;

    /// The outcome of executing one instruction: nothing, or how execution ends abruptly: the trap,
    /// or the exception no handler of the invocation caught.
    using Step = std::expected<void, Abrupt>;

    /// What memory.grow and table.grow push when the store refuses: -1, as an address of either type
    /// reads it.
    constexpr auto RefusedGrowth = std::numeric_limits<uint64_t>::max();

    /// A trap that names an index: call_indirect's table element, an i32 index zero-extended.
    ///
    /// The subject keeps the index's 64 bits as an int64_t, as the interpreter's Int64.to_string
    /// spells it, so an i64 index of 2^64 - 1 reads -1.
    [[nodiscard]] std::unexpected<Trap> trapNaming(TrapCode code, uint64_t subject) noexcept
    {
        return std::unexpected { Trap { code, std::bit_cast<int64_t>(subject) } };
    }

    // --- Values -------------------------------------------------------------------------------

    /// Whether a value of @p T is a number with its bits (a named concept, not `if constexpr (requires ...)`
    /// in the lambda that visits it, which MSVC 19.52 mis-evaluates).
    template <typename T>
    concept HasBits = requires(T const& value) { value.bits; };

    /// The bits of a number value, zero-extended. Precondition (checked): @p value is a number.
    [[nodiscard]] uint64_t rawBits(Value const& value)
    {
        return std::visit(
            [](auto const& number) -> uint64_t {
                if constexpr (HasBits<decltype(number)>)
                    return number.bits;
                else
                    core::todo("rawBits of a value that is no number"); // uncovered(raw-bits)
            },
            value);
    }

    /// The number value of @p kind whose bits are the low bits of @p raw.
    [[nodiscard]] Value numberOf(ValueKind kind, uint64_t raw)
    {
        switch (kind)
        {
            case ValueKind::I32: return I32 { static_cast<uint32_t>(raw) };
            case ValueKind::I64: return I64 { raw };
            case ValueKind::F32: return F32 { static_cast<uint32_t>(raw) };
            case ValueKind::F64: return F64 { raw };
            case ValueKind::V128:       // uncovered(number-of)
            case ValueKind::Ref: break; // uncovered(number-of)
        }
        // uncovered-begin(number-of)
        core::todo("numberOf a kind that is no number");
    }
    // uncovered-end(number-of)

    // --- Memory accesses ----------------------------------------------------------------------

    /// The little-endian bytes @p raw's low @p width bytes are, read back; sign-extended if asked.
    [[nodiscard]] constexpr uint64_t widen(uint64_t raw, uint32_t width, Extension extension) noexcept
    {
        if (extension == Extension::Zero || width == sizeof(uint64_t))
            return raw;
        auto const unused = 64U - (8U * width);
        return static_cast<uint64_t>(static_cast<int64_t>(raw << unused) >> unused);
    }

    // --- The machine --------------------------------------------------------------------------

    /// What a branch to a label does with it: leaves a block, or repeats a loop; and whether an
    /// exception unwinding past it may be caught there.
    enum class LabelKind : uint8_t
    {
        Block,    ///< A block or if: a branch continues after its end, and the label is gone.
        Loop,     ///< A loop: a branch continues at its start, and the label stays.
        TryTable, ///< A try_table: branched to as a block; its catch clauses catch at it.
    };

    /// A label on the label stack: a structured control instruction being executed.
    struct Label
    {
        LabelKind kind = LabelKind::Block;     ///< What a branch to it does.
        uint32_t arity = 0;                    ///< How many values a branch to it carries.
        std::size_t height = 0;                ///< The operand stack height beneath its operands.
        uint32_t continuation = 0;             ///< The instruction a branch to it continues at.
        Instruction const* tryTable = nullptr; ///< A TryTable label's instruction, holding its clauses.
    };

    /// An activation of a Wasm function.
    struct Frame
    {
        ModuleInstance* instance = nullptr;     ///< The instance the function belongs to.
        uint32_t instanceAddress = 0;           ///< That instance's address in the store.
        binary::Function const* code = nullptr; ///< Its code.
        std::size_t localsBase = 0;             ///< Its first local's index in the locals stack.
        std::size_t labelsBase = 0;             ///< The label stack's height when it began.
        std::size_t valuesBase = 0;             ///< The operand stack's height when it began.
        uint32_t arity = 0;                     ///< How many results it returns.
        uint32_t pc = 0;                        ///< The index of its next instruction.
        uint64_t cost = 0; ///< Its static stack cost, charged to the store until it ends.
    };

    /// The parameter and result counts of a block type.
    struct BlockArity
    {
        uint32_t params = 0;
        uint32_t results = 0;
    };

    /// Where the newest frame stands, as its pc says it.
    enum class NewestFrameAt : uint8_t
    {
        PastInstruction, ///< In the instruction before its pc: a call, while a host function runs.
        Instruction,     ///< Before the instruction at its pc, which an observer is told of.
    };

    /// Whether the loop has something to do before the next instruction (Machine::attend()).
    enum class Attention : uint8_t
    {
        None,   ///< Nothing: a frame is left, and nobody is told of its instruction.
        Needed, ///< No frame is left, or an observer is told of every instruction.
    };

    /// Whether the loop executes another instruction.
    enum class Loop : uint8_t
    {
        Ends,
        GoesOn,
    };

    /// One invocation's execution: the operand, locals, label and frame stacks, all on the heap.
    ///
    /// Its operand and locals stacks are roots (garbagecollection::IRootSource), registered with the store
    /// while it lives, so that a collection keeps every object and exception they refer to, in its frames
    /// and in those of every invocation it is nested in.
    ///
    /// An instruction observer reads it as a debugger reads an engine (runtime::IDebuggedInvocation): its
    /// stacks as they are, since it holds what the spec's state holds.
    class Machine final: public garbagecollection::IRootSource, public runtime::IDebuggedInvocation
    {
      public:
        /// @param store The store to execute on.
        /// @param executor What a host function it calls re-enters the guest through: the interpreter.
        /// @param depth The frames active over every invocation in progress; kept up to date.
        /// @param writes Told of every memory write; null outside tests.
        /// @param instructions Told of every instruction; null outside tests.
        /// @param relaxed The choice each relaxed SIMD operator computes.
        Machine(Store& store,
                runtime::ICodeExecutor& executor,
                uint32_t& depth,
                IMemoryWriteObserver* writes,
                IInstructionObserver* instructions,
                numerics::RelaxedChoicePolicy const& relaxed):
            _store { store },
            _executor { executor },
            _depth { depth },
            _writes { writes },
            _instructions { instructions },
            _relaxed { relaxed },
            _rootsRegistration { store.rootSources(), *this }
        {
        }

        Machine(Machine const&) = delete;
        Machine(Machine&&) = delete;
        Machine& operator=(Machine const&) = delete;
        Machine& operator=(Machine&&) = delete;

        /// Gives back the depth and the stack charges of the frames a trap, an uncaught exception or an
        /// interrupt left behind, and tells the observer, if any, that it ended.
        ~Machine() override
        {
            _depth -= static_cast<uint32_t>(_frames.size());
            for (auto const& frame: _frames)
                _store.releaseFrame(frame.cost);
            if (_instructions != nullptr)
                _instructions->ended(*this);
        }

        /// Visits its operand and locals stacks: every operand and local of its active frames, in place.
        /// @param visitor Receives them.
        /// @return Stop once a visit answered Stop.
        [[nodiscard]] garbagecollection::RootWalk visitRoots(garbagecollection::RootVisitor& visitor) override
        {
            using garbagecollection::RootEncoding;
            if (visitor.visitCells(RootEncoding::ValueCell, std::span { _values })
                == garbagecollection::RootWalk::Stop)
                return garbagecollection::RootWalk::Stop;
            return visitor.visitCells(RootEncoding::ValueCell, std::span { _locals });
        }

        /// Whether @p bytes overlap its operand or locals stack: an allocation's pending values must not
        /// (D18).
        [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override
        {
            return garbagecollection::overlaps(std::span<Value const> { _values }, bytes)
                   || garbagecollection::overlaps(std::span<Value const> { _locals }, bytes);
        }

        /// Invokes @p function with @p args and writes its results to @p results.
        [[nodiscard]] Step run(FuncAddr function, std::span<Value const> args, std::span<Value> results)
        {
            auto const& type = _store.functionType(function);
            // The caller's to check: arguments of the function's types, references in this store.
            Require(runtime::checkValues(_store, args, type.params).has_value());
            Require(results.size() == type.results.size());
            _values.assign(args.begin(), args.end());
            if (auto const entered = enterCallee(function, callerInstance()); !entered)
                return entered;
            while (_attention == Attention::None || attend() == Loop::GoesOn)
            {
                auto& frame = _frames.back();
                auto const& instruction = frame.code->body[frame.pc];
                ++frame.pc;
                if (auto const step = execute(instruction); !step)
                    return step;
            }
            Require(_values.size() == results.size());
            std::ranges::copy(_values, results.begin());
            return {};
        }

        // --- What an instruction observer reads ---

        [[nodiscard]] uint32_t frameCount() const noexcept override
        {
            // At most StoreLimits::maxCallDepth, a uint32_t.
            return static_cast<uint32_t>(_frames.size());
        }

        [[nodiscard]] DebugPosition position(uint32_t frame) const override
        {
            auto const& record = _frames[indexOf(frame)];
            auto const isBefore = frame == 0 && _newestFrameAt == NewestFrameAt::Instruction;
            // The pc is past the instruction a frame is in, and only a call leaves a frame in one.
            return { .instance = record.instanceAddress,
                     .codeIndex = static_cast<uint32_t>(record.code - record.instance->module->code.data()),
                     .instruction = isBefore ? record.pc : record.pc - 1 };
        }

        [[nodiscard]] std::optional<TagAddr> thrownTag() const override
        {
            auto const& record = _frames.back();
            auto const& instruction = record.code->body[position(0).instruction];
            if (instruction.opcode == Opcode::Throw)
                return record.instance->tags.at(instruction.a);
            if (instruction.opcode != Opcode::ThrowRef)
                return std::nullopt;
            auto const reference = std::get<Ref>(_values.back());
            if (reference.kind == RefKind::Null)
                return std::nullopt;
            return _store.exception(reference.address).tag;
        }

        void readLocals(uint32_t frame, std::vector<Value>& into) const override
        {
            auto const index = indexOf(frame);
            auto const end = index + 1 == _frames.size() ? _locals.size() : _frames[index + 1].localsBase;
            into.assign(at(_locals, _frames[index].localsBase), at(_locals, end));
        }

        /// Every frame has: an observer is told of no trap.
        [[nodiscard]] bool hasOperands(uint32_t frame) const override
        {
            return indexOf(frame) < _frames.size();
        }

        void readOperands(uint32_t frame, std::vector<Value>& into) const override
        {
            // A call moved its arguments off the stack, so a caller's operands end where its callee's begin.
            auto const index = indexOf(frame);
            auto const end = index + 1 == _frames.size() ? _values.size() : _frames[index + 1].valuesBase;
            into.assign(at(_values, _frames[index].valuesBase), at(_values, end));
        }

        void writeLocal(uint32_t frame, uint32_t local, Value const& value) override
        {
            auto const index = indexOf(frame);
            auto const end = index + 1 == _frames.size() ? _locals.size() : _frames[index + 1].localsBase;
            auto const base = _frames[index].localsBase;
            Require(local < end - base);
            _locals[base + local] = value;
        }

      private:
        /// The place of frame @p frame, counted from the newest, in _frames; it must be one (checked).
        [[nodiscard]] std::size_t indexOf(uint32_t frame) const
        {
            Require(frame < _frames.size());
            return _frames.size() - 1 - frame;
        }

        /// The iterator to place @p index of @p stack.
        [[nodiscard]] static std::vector<Value>::const_iterator at(std::vector<Value> const& stack,
                                                                   std::size_t index)
        {
            return stack.begin() + static_cast<std::ptrdiff_t>(index);
        }

        /// Does what the loop pauses for before an instruction: ends it once no frame is left, and tells the
        /// observer of the newest frame's next instruction. Out of line, so that the loop pays for the test
        /// of _attention alone, an observer or none.
        [[nodiscard]] ISOLINE_COLD Loop attend()
        {
            if (_frames.empty())
                return Loop::Ends;
            _newestFrameAt = NewestFrameAt::Instruction;
            _instructions->before(*this, _depth);
            _newestFrameAt = NewestFrameAt::PastInstruction;
            return Loop::GoesOn;
        }

        [[nodiscard]] Frame& frame() noexcept { return _frames.back(); }

        [[nodiscard]] ModuleInstance& instance() noexcept { return *frame().instance; }

        // --- Operand stack ---

        void push(Value value) { _values.push_back(value); }

        [[nodiscard]] Value pop()
        {
            Require(!_values.empty());
            auto const value = _values.back();
            _values.pop_back();
            return value;
        }

        [[nodiscard]] uint32_t popI32() { return std::get<I32>(pop()).bits; }

        [[nodiscard]] Ref popRef() { return std::get<Ref>(pop()); }

        /// Pops an address, an offset or a size of a memory or table of @p type.
        [[nodiscard]] uint64_t popAddress(AddressType type)
        {
            return type == AddressType::I64 ? std::get<I64>(pop()).bits : popI32();
        }

        /// Pushes @p value as a value of @p type; -1 wraps to all ones, as memory.grow's failure.
        void pushAddress(AddressType type, uint64_t value)
        {
            push(type == AddressType::I64 ? Value { I64 { value } }
                                          : Value { I32 { static_cast<uint32_t>(value) } });
        }

        /// Keeps the top @p arity values, dropping every value between them and @p height.
        void keepTop(uint32_t arity, std::size_t height)
        {
            Require(_values.size() >= height + arity);
            // erase, as the kept values may start where they land (nothing between them and
            // height), which std::move's precondition forbids.
            _values.erase(_values.begin() + static_cast<std::ptrdiff_t>(height),
                          _values.end() - static_cast<std::ptrdiff_t>(arity));
        }

        // --- Calls ---

        /// Polls the store at @p site (Store::poll()).
        /// @param site Where execution polls.
        /// @return Nothing to go on, or Trap{Interrupted}.
        [[nodiscard]] Step poll(PollSite site) noexcept
        {
            if (auto const polled = _store.poll(site); !polled)
                return std::unexpected { Abrupt { polled.error() } };
            return {};
        }

        /// What a bulk operation polls before each granule (runtime::forEachGranule()).
        [[nodiscard]] auto granulePoll() noexcept
        {
            return [this]() noexcept {
                return _store.poll(PollSite::BulkGranule);
            };
        }

        /// Enters @p address, the one routine every call, tail call and the embedder's entry go
        /// through: makes the access of a `context.get` or `context.set` (accessContextSlot()), which neither
        /// polls nor charges; or polls at FunctionEntry, then pushes a Wasm frame, its arguments moved off
        /// the operand stack into its locals, or runs a host function to completion. Either charges its
        /// frame's static cost to the store first (validate::ValidatedModule::frameCost(),
        /// runtime::hostFrameCost()), after the poll and the depth check, and traps with
        /// CallStackExhausted when that would exceed StoreLimits::maxStackValues, as the spec lets an
        /// implementation do when a resource runs out; so does a Wasm frame at maxCallDepth. The
        /// validator bounds each frame's operands and labels, so the stacks never hold more than the
        /// charged sum.
        /// @param address The callee.
        /// @param caller The instance a host callee is called by; nullopt for the embedder.
        [[nodiscard]] Step enterCallee(FuncAddr address, std::optional<uint32_t> caller)
        {
            auto const& function = _store.function(address);
            if (auto const access = function.contextSlot)
            {
                accessContextSlot(function, *access);
                return {};
            }
            if (auto const polled = poll(PollSite::FunctionEntry); !polled)
                return polled;
            if (function.isHost())
                return callHost(function, caller);
            if (_depth >= _store.limits().maxCallDepth)
                return trap(TrapCode::CallStackExhausted);

            auto& owner = _store.moduleInstance(function.moduleInstance);
            auto const& code = owner.module->code.at(function.codeIndex);
            auto const& type = _store.type(function.typeId);
            // Only an instance of no code lacks its validated module (Store::addModuleInstance()).
            auto const cost = owner.validated->frameCost(function.codeIndex);
            if (auto const charged = _store.chargeFrame(cost); !charged)
                return std::unexpected { Abrupt { charged.error() } };
            auto const paramCount = static_cast<std::ptrdiff_t>(type.params.size());
            auto const localsBase = _locals.size();
            _locals.insert(_locals.end(), _values.end() - paramCount, _values.end());
            _values.resize(_values.size() - static_cast<std::size_t>(paramCount));
            // A reference local starts as the null of its hierarchy, its bottom, as ref.null's (nullOf()).
            for (auto const& run: code.locals)
                _locals.insert(
                    _locals.end(),
                    run.count,
                    runtime::defaultValue(run.type, runtime::SectionKinds { owner.module->types }));
            _frames.push_back(Frame { .instance = &owner,
                                      .instanceAddress = function.moduleInstance,
                                      .code = &code,
                                      .localsBase = localsBase,
                                      .labelsBase = _labels.size(),
                                      .valuesBase = _values.size(),
                                      .arity = static_cast<uint32_t>(type.results.size()),
                                      .pc = 0,
                                      .cost = cost });
            ++_depth;
            _attention = _attentionInFrames;
            return {};
        }

        /// The instance of the current frame: the caller of a function it calls; nullopt before the
        /// first frame, when the embedder is the caller.
        [[nodiscard]] std::optional<uint32_t> callerInstance() const noexcept
        {
            if (_frames.empty())
                return std::nullopt;
            return _frames.back().instanceAddress;
        }

        /// Runs a host function synchronously, through runtime::callHostFunction(), the one host-frame
        /// routine of every engine: it charges the frame, escapes the arguments, calls the host under a
        /// HostCallScope, checks its outcome and polls at HostReturn. Its arguments leave the operand
        /// stack, and its results take their place. An exception it throws, one of the store's, is
        /// thrown on in its caller.
        /// @param function The host function.
        /// @param caller The instance whose code called it; nullopt when the embedder did.
        [[nodiscard]] Step callHost(FunctionInstance const& function, std::optional<uint32_t> caller)
        {
            auto const& type = _store.type(function.typeId);
            auto const paramCount = static_cast<std::ptrdiff_t>(type.params.size());
            auto const args = std::vector<Value>(_values.end() - paramCount, _values.end());
            _values.resize(_values.size() - static_cast<std::size_t>(paramCount));
            auto results = std::vector<Value>(type.results.size());
            if (auto const done =
                    runtime::callHostFunction(_store, _executor, function, caller, args, results);
                !done)
            {
                if (auto const* thrown = std::get_if<Thrown>(&done.error()))
                    return unwind(thrown->exception);
                return std::unexpected { done.error() };
            }
            _values.insert(_values.end(), results.begin(), results.end());
            return {};
        }

        /// Makes the access @p access of @p function, a `context.get` or `context.set`, through
        /// runtime::callContextSlot(), the one routine of every engine: its argument leaves the operand
        /// stack, or its result is pushed.
        void accessContextSlot(FunctionInstance const& function, runtime::ContextSlotAccess access)
        {
            auto const& type = _store.type(function.typeId);
            auto const paramCount = type.params.size();
            auto result = std::array<Value, 1> {};
            auto const results = std::span { result }.first(type.results.size());
            runtime::callContextSlot(_store, access, std::span { _values }.last(paramCount), results);
            _values.resize(_values.size() - paramCount);
            _values.insert(_values.end(), results.begin(), results.end());
        }

        /// Returns from the current frame, its results left on the operand stack.
        void doReturn() { discardFrame(frame().arity); }

        /// Discards the current frame: its labels, its locals and its operands but the top @p keep,
        /// which move down to where its operands began; and gives its stack charge back. Every frame
        /// that ends goes through here, but those a trap leaves behind (~Machine()).
        void discardFrame(uint32_t keep)
        {
            auto const ending = frame();
            keepTop(keep, ending.valuesBase);
            _labels.resize(ending.labelsBase);
            _locals.resize(ending.localsBase);
            _frames.pop_back();
            if (_frames.empty())
                _attention = Attention::Needed;
            --_depth;
            _store.releaseFrame(ending.cost);
        }

        /// Tail-calls @p address: discards the current frame but the callee's arguments, its charge
        /// given back, then enters it in the frame's place. A Wasm callee's frame replaces it, so
        /// neither the depth nor the stacks grow; a host callee runs, and its results are the current
        /// frame's.
        [[nodiscard]] Step tailCall(FuncAddr address)
        {
            // A host callee is called by the instance whose frame it replaces.
            auto const caller = callerInstance();
            discardFrame(static_cast<uint32_t>(_store.functionType(address).params.size()));
            return enterCallee(address, caller);
        }

        /// The function call_indirect and return_call_indirect call: the table element the popped
        /// index names, which must hold a function of the instruction's type or of one declared below it.
        [[nodiscard]] std::expected<FuncAddr, Abrupt> indirectCallee(Instruction const& instruction)
        {
            auto const& table = _store.table(instance().tables.at(instruction.b));
            auto const index = popAddress(table.type.limits.addressType);
            if (index >= table.size())
                return trapNaming(TrapCode::UndefinedElement, index);
            auto const reference = table.element(index);
            if (reference.kind == RefKind::Null)
                return trapNaming(TrapCode::UninitializedElement, index);
            // The function's type is the instruction's (the fast path), or declared below it (Wasm 3.0).
            auto const actual = _store.function(reference.address).typeId;
            auto const required = instance().types.at(instruction.a);
            if (actual != required && !_store.isTypeSubtype(actual, required))
                return trap(TrapCode::IndirectCallTypeMismatch);
            return reference.address;
        }

        /// The function call_ref and return_call_ref call: the popped reference's.
        [[nodiscard]] std::expected<FuncAddr, Abrupt> referencedCallee()
        {
            // Validation typed the reference (ref null $t), so only null is a trap. Every value that
            // crosses the host boundary (arguments, host results, exception payloads) is checked
            // against its type, reference heaps included (runtime::checkValues()), so the function's
            // type is $t or declared below it: Wasm 3.0's call_ref checks nothing more at run time,
            // and its type need not equal $t.
            auto const reference = popRef();
            if (reference.kind == RefKind::Null)
                return trap(TrapCode::NullFunctionReference);
            return reference.address;
        }

        // --- Control ---

        [[nodiscard]] BlockArity blockArity(Instruction const& instruction)
        {
            switch (instruction.blockKind)
            {
                case binary::BlockType::Kind::Empty: return {};
                case binary::BlockType::Kind::Value: return { .params = 0, .results = 1 };
                case binary::BlockType::Kind::TypeIndex: break;
            }
            auto const& type = instance().module->funcType(instruction.a);
            return { .params = static_cast<uint32_t>(type.params.size()),
                     .results = static_cast<uint32_t>(type.results.size()) };
        }

        /// Enters a block, loop, if or try_table whose operands are on the stack. Its label is within
        /// its frame's charged cost (the frame shape's deepest label nesting).
        void enter(Instruction const& instruction, LabelKind kind)
        {
            auto const arity = blockArity(instruction);
            _labels.push_back(Label {
                .kind = kind,
                .arity = kind == LabelKind::Loop ? arity.params : arity.results,
                .height = _values.size() - arity.params,
                // A loop's body starts after it, at the frame's next instruction already.
                .continuation = kind == LabelKind::Loop ? frame().pc : instruction.endIndex + 1,
                .tryTable = kind == LabelKind::TryTable ? &instruction : nullptr,
            });
        }

        /// Branches to label @p depth, the one routine every branching instruction and every catch
        /// goes through: polls at LoopBackEdge when the label is a loop's. The label one beyond the
        /// innermost is the function body's, and a branch to it returns.
        /// @return Nothing, or Trap{Interrupted} from the poll.
        [[nodiscard]] Step transferToLabel(uint32_t depth)
        {
            auto const labelCount = _labels.size() - frame().labelsBase;
            Require(depth <= labelCount);
            if (depth == labelCount)
            {
                doReturn();
                return {};
            }
            auto const index = _labels.size() - 1 - depth;
            auto const label = _labels[index];
            if (label.kind == LabelKind::Loop)
            {
                if (auto const polled = poll(PollSite::LoopBackEdge); !polled)
                    return polled;
            }
            keepTop(label.arity, label.height);
            _labels.resize(label.kind == LabelKind::Loop ? index + 1 : index);
            frame().pc = label.continuation;
            return {};
        }

        [[nodiscard]] Step branchTable(Instruction const& instruction)
        {
            auto const labels = binary::labelsOf(*frame().code, instruction);
            auto const selector = popI32();
            return transferToLabel(selector < labels.size() - 1 ? labels[selector] : labels.back());
        }

        [[nodiscard]] Step ifThen(Instruction const& instruction)
        {
            auto const condition = popI32();
            enter(instruction, LabelKind::Block);
            if (condition != 0)
                return {};
            // Into the else branch, or to the end, whose execution leaves the label.
            frame().pc = instruction.elseIndex == instruction.endIndex ? instruction.endIndex
                                                                       : instruction.elseIndex + 1;
            return {};
        }

        // --- Exceptions ---

        /// Executes throw: allocates an exception of the instruction's tag, its payload popped, and
        /// throws it; traps with ExceptionLimitExceeded when the store may hold no more.
        [[nodiscard]] Step throwException(Instruction const& instruction)
        {
            auto const tag = instance().tags.at(instruction.a);
            auto const count = static_cast<std::ptrdiff_t>(_store.type(_store.tag(tag).typeId).params.size());
            auto payload = std::vector<Value>(_values.end() - count, _values.end());
            _values.resize(_values.size() - static_cast<std::size_t>(count));
            auto const exception = _store.addException(tag, std::move(payload));
            if (!exception)
                return std::unexpected { Abrupt { exception.error() } };
            return unwind(*exception);
        }

        /// Executes throw_ref: throws the popped exception again, or traps on a null reference.
        [[nodiscard]] Step throwReference()
        {
            auto const reference = popRef();
            if (reference.kind == RefKind::Null)
                return trap(TrapCode::NullExceptionReference);
            Require(reference.kind == RefKind::Exn);
            return unwind(reference.address);
        }

        /// Throws @p exception: unwinds the labels of the current frame, innermost first, then the
        /// frame, and so on outwards, in a loop, until a try_table's clause catches it. Its first
        /// clause that does, by tag (by TagAddr, so an imported tag is the tag it imports) or catching
        /// all, gets the operand stack as the try_table found it, pushes what it hands its label and
        /// branches there, as from outside the try_table.
        ///
        /// It polls at Unwind every runtime::UnwindPollItems labels, catch clauses and frames it
        /// scans, so a throw past many of them stays interruptible.
        /// @return Nothing once caught; Thrown when no frame of this invocation catches it; or
        ///         Trap{Interrupted} from a poll.
        [[nodiscard]] Step unwind(ExnAddr exception)
        {
            auto const& thrown = _store.exception(exception);
            auto scanned = uint64_t { 0 };
            auto const scan = [&]() noexcept -> Step {
                ++scanned;
                if (scanned % runtime::UnwindPollItems != 0)
                    return {};
                return poll(PollSite::Unwind);
            };
            while (!_frames.empty())
            {
                while (_labels.size() > frame().labelsBase)
                {
                    if (auto const polled = scan(); !polled)
                        return polled;
                    auto const label = _labels.back();
                    _labels.pop_back();
                    if (label.kind != LabelKind::TryTable)
                        continue;
                    for (auto const& clause: binary::catchClausesOf(*frame().code, *label.tryTable))
                    {
                        if (auto const polled = scan(); !polled)
                            return polled;
                        if (!catches(clause, thrown.tag))
                            continue;
                        _values.resize(label.height);
                        if (binary::catchesByTag(clause.kind))
                            _values.insert(_values.end(), thrown.payload.begin(), thrown.payload.end());
                        if (binary::handsReference(clause.kind))
                            push(Ref { .kind = RefKind::Exn,
                                       .heap = { .kind = binary::AbstractHeapType::Exn },
                                       .address = exception });
                        return transferToLabel(clause.label);
                    }
                }
                // No handler in this frame: it ends, and its caller's labels are tried next.
                if (auto const polled = scan(); !polled)
                    return polled;
                discardFrame(0);
            }
            return std::unexpected { Abrupt { Thrown { .exception = exception } } };
        }

        /// Whether @p clause, of the current frame, catches an exception of @p tag.
        [[nodiscard]] bool catches(CatchClause const& clause, runtime::TagAddr tag)
        {
            return !binary::catchesByTag(clause.kind) || instance().tags.at(clause.tag) == tag;
        }

        void end()
        {
            if (_labels.size() > frame().labelsBase)
                _labels.pop_back();
            else
                doReturn();
        }

        // --- Memory ---

        [[nodiscard]] runtime::MemoryInstance& memory(uint32_t index)
        {
            return _store.memory(memoryAddress(index));
        }

        /// The store address of the current instance's memory @p index.
        [[nodiscard]] runtime::MemAddr memoryAddress(uint32_t index) { return instance().memories.at(index); }

        /// Tells the observer, if any, that @p bytes at @p offset of memory @p index were written, as @p
        /// kind.
        void tellWritten(uint32_t index, uint64_t offset, uint64_t bytes, MemoryWriteKind kind)
        {
            if (_writes != nullptr)
                _writes->written(
                    MemoryRange { .memory = memoryAddress(index), .offset = offset, .bytes = bytes }, kind);
        }

        /// The address of a load or store of @p width bytes at @p address + @p offset in a memory of
        /// @p size bytes, or nullopt when it is out of bounds.
        [[nodiscard]] static std::optional<uint64_t> effectiveAddress(uint64_t address,
                                                                      uint64_t offset,
                                                                      uint64_t width,
                                                                      uint64_t size) noexcept
        {
            if (offset > size || address > size - offset || !fits(address + offset, width, size))
                return std::nullopt;
            return address + offset;
        }

        /// Reads the bytes of @p memory at @p effective into @p bytes: in relaxed steps on a shared memory
        /// (readSharedBytes()), plainly on an unshared one.
        static void loadBytes(AtomicMemory const& memory,
                              uint64_t effective,
                              std::span<std::byte> bytes) noexcept
        {
            if (memory.sharing == binary::Sharing::Shared)
                readSharedBytes(memory.base + effective, bytes);
            else
                std::ranges::copy(std::span { memory.base + effective, bytes.size() }, bytes.begin());
        }

        /// Writes @p bytes to @p memory at @p effective, as loadBytes() reads them.
        static void storeBytes(AtomicMemory const& memory,
                               uint64_t effective,
                               std::span<std::byte const> bytes) noexcept
        {
            if (memory.sharing == binary::Sharing::Shared)
                writeSharedBytes(memory.base + effective, bytes);
            else
                std::ranges::copy(bytes, memory.base + effective);
        }

        /// Executes a load or store. Bytes are composed and decomposed little-endian whatever the host's
        /// byte order, and the memory's bytes are fetched afresh: a shared memory's in relaxed steps (D5).
        [[nodiscard]] Step accessMemory(MemoryAccess const& row, Instruction const& instruction)
        {
            if (row.value == ValueKind::V128)
                return accessVector(row, instruction);
            auto const width = uint32_t { row.width };
            auto const raw = row.access == MemoryAccessKind::Store ? rawBits(pop()) : uint64_t { 0 };
            auto& target = memory(instruction.b);
            auto const address = popAddress(target.type.limits.addressType);
            auto const view = atomicMemoryOf(target);
            auto const effective = effectiveAddress(address, instruction.c, width, view.length);
            if (!effective)
                return trap(TrapCode::OutOfBoundsMemoryAccess);
            auto buffer = std::array<std::byte, 8> {};
            auto const bytes = std::span { buffer }.first(width);
            if (row.access == MemoryAccessKind::Store)
            {
                for (auto const index: std::views::iota(0U, width))
                    bytes[index] = static_cast<std::byte>(raw >> (8U * index));
                storeBytes(view, *effective, bytes);
                tellWritten(instruction.b,
                            *effective,
                            width,
                            row.value == ValueKind::F32 || row.value == ValueKind::F64
                                ? MemoryWriteKind::Float
                                : MemoryWriteKind::Bytes);
                return {};
            }
            loadBytes(view, *effective, bytes);
            auto loaded = uint64_t { 0 };
            for (auto const index: std::views::iota(0U, width))
                loaded |= uint64_t { std::to_integer<uint8_t>(bytes[index]) } << (8U * index);
            push(numberOf(row.value, widen(loaded, width, row.extension)));
            return {};
        }

        /// Executes a v128 load or store, as accessMemory does a scalar one: the vector is
        /// composed from, or decomposed into, its little-endian bytes (v128FromBytes, v128ToBytes),
        /// and the row's shape says which of them the memory's bytes are.
        [[nodiscard]] Step accessVector(MemoryAccess const& row, Instruction const& instruction)
        {
            auto const width = std::size_t { row.width };
            // A store's value, or the vector a lane access changes; the operand above the address.
            auto vector = row.access == MemoryAccessKind::Store || row.shape == VectorShape::Lane
                              ? runtime::v128ToBytes(std::get<V128>(pop()))
                              : std::array<std::byte, 16> {};
            auto& target = memory(instruction.b);
            auto const address = popAddress(target.type.limits.addressType);
            auto const view = atomicMemoryOf(target);
            auto const effective = effectiveAddress(address, instruction.c, width, view.length);
            if (!effective)
                return trap(TrapCode::OutOfBoundsMemoryAccess);
            auto buffer = std::array<std::byte, 16> {};
            auto const bytes = std::span { buffer }.first(width);
            // Where in the vector the accessed bytes sit: lane `lane` of a lane access, else the start.
            auto const offset = row.shape == VectorShape::Lane ? width * instruction.lane : std::size_t { 0 };
            auto const lanes = std::span { vector }.subspan(offset, width);
            if (row.access == MemoryAccessKind::Store)
            {
                storeBytes(view, *effective, lanes);
                tellWritten(instruction.b, *effective, width, MemoryWriteKind::Bytes);
                return {};
            }
            loadBytes(view, *effective, bytes);
            std::ranges::copy(bytes, lanes.begin());
            switch (row.shape)
            {
                case VectorShape::Extend8x8:
                case VectorShape::Extend16x4:
                case VectorShape::Extend32x2: vector = widenLanes(row, bytes); break;
                case VectorShape::Splat:
                    for (auto const lane: std::views::iota(std::size_t { 1 }, vector.size() / width))
                        std::ranges::copy(bytes, std::span { vector }.subspan(lane * width, width).begin());
                    break;
                case VectorShape::Whole:
                case VectorShape::Zero:
                case VectorShape::Lane: break;
            }
            push(runtime::v128FromBytes(vector));
            return {};
        }

        /// The bytes of the vector a widening load of @p row yields from the 8 bytes @p bytes: each
        /// lane of memoryLaneWidth() bytes widened, per the row's extension, to twice its width.
        [[nodiscard]] static std::array<std::byte, 16> widenLanes(MemoryAccess const& row,
                                                                  std::span<std::byte const> bytes) noexcept
        {
            auto const laneWidth = row.memoryLaneWidth();
            auto result = std::array<std::byte, 16> {};
            for (auto const lane: std::views::iota(0U, row.width / laneWidth))
            {
                auto raw = uint64_t { 0 };
                for (auto const index: std::views::iota(0U, laneWidth))
                    raw |= uint64_t { std::to_integer<uint8_t>(bytes[(lane * laneWidth) + index]) }
                           << (8U * index);
                auto const widened = widen(raw, laneWidth, row.extension);
                for (auto const index: std::views::iota(0U, 2 * laneWidth))
                    result[(lane * 2 * laneWidth) + index] = static_cast<std::byte>(widened >> (8U * index));
            }
            return result;
        }

        void memoryGrow(Instruction const& instruction)
        {
            auto const address = instance().memories.at(instruction.a);
            auto const type = _store.memory(address).type.limits.addressType;
            auto const delta = popAddress(type);
            pushAddress(type, _store.growMemory(address, delta).value_or(RefusedGrowth));
        }

        /// memory.size: of a shared memory, a sequentially consistent load of its length (D4).
        void memorySize(Instruction const& instruction)
        {
            auto& target = memory(instruction.a);
            pushAddress(target.type.limits.addressType,
                        atomicMemoryOf(target).length / binary::pageSize(target.type));
        }

        [[nodiscard]] Step memoryFill(Instruction const& instruction)
        {
            auto& target = memory(instruction.a);
            auto const type = target.type.limits.addressType;
            auto const count = popAddress(type);
            auto const value = static_cast<std::byte>(popI32());
            auto const destination = popAddress(type);
            auto poll = granulePoll();
            auto const view = atomicMemoryOf(target);
            auto filled =
                view.sharing == binary::Sharing::Shared
                    ? runtime::fillSharedBytes(view.base,
                                               view.length,
                                               destination,
                                               count,
                                               std::to_integer<uint8_t>(value),
                                               TrapCode::OutOfBoundsMemoryAccess,
                                               poll)
                    : runtime::fillItems(
                          target.bytes(), destination, count, value, TrapCode::OutOfBoundsMemoryAccess, poll);
            if (filled)
                tellWritten(instruction.a, destination, count, MemoryWriteKind::Bytes);
            return filled;
        }

        [[nodiscard]] Step memoryCopy(Instruction const& instruction)
        {
            auto& destinationMemory = memory(instruction.a);
            auto& sourceMemory = memory(instruction.b);
            auto const destinationType = destinationMemory.type.limits.addressType;
            auto const sourceType = sourceMemory.type.limits.addressType;
            auto const countType = copyCountType(destinationType, sourceType);
            auto const count = popAddress(countType);
            auto const source = popAddress(sourceType);
            auto const destination = popAddress(destinationType);
            auto poll = granulePoll();
            auto const from = atomicMemoryOf(sourceMemory);
            auto const to = atomicMemoryOf(destinationMemory);
            auto copied = from.sharing == binary::Sharing::Shared || to.sharing == binary::Sharing::Shared
                              ? runtime::copySharedBytes(from.base,
                                                         from.length,
                                                         source,
                                                         to.base,
                                                         to.length,
                                                         destination,
                                                         count,
                                                         TrapCode::OutOfBoundsMemoryAccess,
                                                         poll)
                              : runtime::copyItems(std::as_const(sourceMemory).bytes(),
                                                   source,
                                                   destinationMemory.bytes(),
                                                   destination,
                                                   count,
                                                   TrapCode::OutOfBoundsMemoryAccess,
                                                   poll);
            if (copied && _writes != nullptr)
                _writes->copied(
                    MemoryRange {
                        .memory = memoryAddress(instruction.a), .offset = destination, .bytes = count },
                    MemoryRange { .memory = memoryAddress(instruction.b), .offset = source, .bytes = count });
            return copied;
        }

        [[nodiscard]] Step memoryInit(Instruction const& instruction)
        {
            auto& target = memory(instruction.b);
            auto const segment = instance().data.at(instruction.a).value_or(std::span<std::byte const> {});
            auto const count = popI32();
            auto const source = popI32();
            auto const destination = popAddress(target.type.limits.addressType);
            auto const view = atomicMemoryOf(target);
            auto initialized = view.sharing == binary::Sharing::Shared
                                   ? runtime::copySegmentToShared(segment,
                                                                  source,
                                                                  count,
                                                                  view.base,
                                                                  view.length,
                                                                  destination,
                                                                  TrapCode::OutOfBoundsMemoryAccess,
                                                                  granulePoll())
                                   : runtime::copySegment(segment,
                                                          source,
                                                          count,
                                                          target.bytes(),
                                                          destination,
                                                          TrapCode::OutOfBoundsMemoryAccess,
                                                          granulePoll());
            if (initialized)
                tellWritten(instruction.b, destination, count, MemoryWriteKind::Bytes);
            return initialized;
        }

        // --- Threads ---

        /// Polls at @p site where its PollSiteTable row has executors poll: an ObserverOnly site only when
        /// the store has a poll observer (D10), so that an unobserved run takes no Atomic poll and its steps
        /// and schedule points are the same as without the site.
        [[nodiscard]] Step pollWhereEmitted(PollSite site) noexcept
        {
            if (runtime::PollSiteTable[static_cast<std::size_t>(site)].emission
                    == runtime::PollEmission::ObserverOnly
                && !_store.isObserved())
                return {};
            return poll(site);
        }

        /// An atomic load, store or read-modify-write (an AtomicAccessTable row): its Atomic poll, then its
        /// checks in AtomicTrapOrderTable's order against the length read after the poll (D4), then the
        /// access, by the reference's own step (executeAtomicStep()), not the kernels the other engines run.
        [[nodiscard]] Step atomicAccess(binary::AtomicAccessRow const& row, Instruction const& instruction)
        {
            auto const& operation = binary::atomicOperationRow(row.operation);
            auto operands = AtomicOperands {};
            for (auto const index:
                 std::views::iota(0U, uint32_t { operation.valueOperands }) | std::views::reverse)
                operands.at(index) = rawBits(pop());
            auto& target = memory(instruction.b);
            auto const address = popAddress(target.type.limits.addressType);
            if (auto const polled = pollWhereEmitted(PollSite::Atomic); !polled)
                return polled;
            auto const view = atomicMemoryOf(target);
            auto const effective = checkAtomicAddress(
                runtime::AtomicAddressUse::Access, view, address, instruction.c, row.widthBytes);
            if (!effective)
                return std::unexpected { effective.error() };
            auto const step = executeAtomicStep(row, view, *effective, operands);
            if (operation.valueResults != 0)
                push(numberOf(row.value.kind, step.result));
            // A load and a compare-exchange that did not match wrote nothing, so nothing is told.
            if (step.write == AtomicWrite::Written)
                tellWritten(instruction.b, *effective, row.widthBytes, MemoryWriteKind::Bytes);
            return {};
        }

        /// The AtomicSynchronizationTable row of @p opcode, which has one.
        [[nodiscard]] static binary::AtomicSynchronizationRow const& synchronizationOf(Opcode opcode) noexcept
        {
            return *std::ranges::find(
                binary::AtomicSynchronizationTable, opcode, &binary::AtomicSynchronizationRow::opcode);
        }

        /// memory.atomic.wait32 and wait64 (D7): the checks in AtomicTrapOrderTable's order (an unshared
        /// memory traps), the AtomicWait poll, its only one, then the store's wait (Store::atomicWait()).
        [[nodiscard]] Step atomicWait(Instruction const& instruction)
        {
            auto const width = *synchronizationOf(instruction.opcode).widthBytes;
            auto const timeout = static_cast<int64_t>(rawBits(pop()));
            auto const expected = rawBits(pop());
            auto& target = memory(instruction.b);
            auto const address = popAddress(target.type.limits.addressType);
            auto const effective = checkAtomicAddress(
                runtime::AtomicAddressUse::Wait, atomicMemoryOf(target), address, instruction.c, width);
            if (!effective)
                return std::unexpected { effective.error() };
            if (auto const polled = poll(PollSite::AtomicWait); !polled)
                return polled;
            // The wait's checks trap on an unshared memory before this, so it has a shared one.
            static_assert(
                runtime::checksAddress(runtime::AtomicAddressUse::Wait, runtime::AtomicCheck::Sharing),
                "memory.atomic.wait checks sharing, so that it never waits on an unshared memory");
            auto const outcome =
                _store.atomicWait(*target.shared(),
                                  *effective,
                                  runtime::ExpectedValue { .value = expected, .widthBytes = width },
                                  timeout);
            if (!outcome)
                return std::unexpected { outcome.error() };
            push(I32 { runtime::WaitOutcomeTable[static_cast<std::size_t>(*outcome)].resultCode });
            return {};
        }

        /// memory.atomic.notify: its Atomic poll, the checks in AtomicTrapOrderTable's order, then the wake
        /// of up to the count of waiters on the address, in FIFO order; an unshared memory has none, so 0.
        [[nodiscard]] Step atomicNotify(Instruction const& instruction)
        {
            auto const width = *synchronizationOf(instruction.opcode).widthBytes;
            auto const count = popI32();
            auto& target = memory(instruction.b);
            auto const address = popAddress(target.type.limits.addressType);
            if (auto const polled = pollWhereEmitted(PollSite::Atomic); !polled)
                return polled;
            auto const view = atomicMemoryOf(target);
            auto const effective =
                checkAtomicAddress(runtime::AtomicAddressUse::Notify, view, address, instruction.c, width);
            if (!effective)
                return std::unexpected { effective.error() };
            push(I32 { view.sharing == binary::Sharing::Shared
                           ? target.shared()->waiters().notify(*effective, count)
                           : 0U });
            return {};
        }

        /// atomic.fence: its Atomic poll, then a sequentially consistent fence.
        [[nodiscard]] Step atomicFence()
        {
            if (auto const polled = pollWhereEmitted(PollSite::Atomic); !polled)
                return polled;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            return {};
        }

        // --- Tables ---

        [[nodiscard]] runtime::TableInstance& table(uint32_t index)
        {
            return _store.table(instance().tables.at(index));
        }

        [[nodiscard]] Step tableGet(Instruction const& instruction)
        {
            auto const& target = table(instruction.a);
            auto const index = popAddress(target.type.limits.addressType);
            if (index >= target.size())
                return trap(TrapCode::OutOfBoundsTableAccess);
            push(target.element(index));
            return {};
        }

        [[nodiscard]] Step tableSet(Instruction const& instruction)
        {
            auto& target = table(instruction.a);
            auto const reference = popRef();
            auto const index = popAddress(target.type.limits.addressType);
            if (index >= target.size())
                return trap(TrapCode::OutOfBoundsTableAccess);
            target.slots()[index] = _store.slotOf(reference);
            return {};
        }

        void tableSize(Instruction const& instruction)
        {
            auto const& target = table(instruction.a);
            pushAddress(target.type.limits.addressType, target.size());
        }

        void tableGrow(Instruction const& instruction)
        {
            auto const address = instance().tables.at(instruction.a);
            auto const type = _store.table(address).type.limits.addressType;
            auto const delta = popAddress(type);
            auto const init = popRef();
            pushAddress(type, _store.growTable(address, delta, init).value_or(RefusedGrowth));
        }

        [[nodiscard]] Step tableFill(Instruction const& instruction)
        {
            auto& target = table(instruction.a);
            auto const type = target.type.limits.addressType;
            auto const count = popAddress(type);
            auto const value = popRef();
            auto const destination = popAddress(type);
            auto poll = granulePoll();
            return runtime::fillItems(target.slots(),
                                      destination,
                                      count,
                                      _store.slotOf(value),
                                      TrapCode::OutOfBoundsTableAccess,
                                      poll);
        }

        [[nodiscard]] Step tableCopy(Instruction const& instruction)
        {
            auto& destinationTable = table(instruction.a);
            auto const& sourceTable = table(instruction.b);
            auto const destinationType = destinationTable.type.limits.addressType;
            auto const sourceType = sourceTable.type.limits.addressType;
            auto const countType = copyCountType(destinationType, sourceType);
            auto const count = popAddress(countType);
            auto const source = popAddress(sourceType);
            auto const destination = popAddress(destinationType);
            auto poll = granulePoll();
            return runtime::copyItems(sourceTable.slots(),
                                      source,
                                      destinationTable.slots(),
                                      destination,
                                      count,
                                      TrapCode::OutOfBoundsTableAccess,
                                      poll);
        }

        [[nodiscard]] Step tableInit(Instruction const& instruction)
        {
            auto& target = table(instruction.b);
            auto const& segment = instance().elements.at(instruction.a);
            auto const items = segment ? std::span<Ref const> { *segment } : std::span<Ref const> {};
            auto const count = popI32();
            auto const source = popI32();
            auto const destination = popAddress(target.type.limits.addressType);
            return runtime::copySegment(items,
                                        source,
                                        count,
                                        target.slots(),
                                        destination,
                                        TrapCode::OutOfBoundsTableAccess,
                                        granulePoll(),
                                        [this](Ref const& reference) { return _store.slotOf(reference); });
        }

        // --- Garbage collection ---

        /// Executes a GC instruction (reference/Aggregates.hpp) on the operand stack, a root while it
        /// allocates, and branches where a br_on_cast or a br_on_cast_fail says.
        [[nodiscard]] Step aggregate(Instruction const& instruction)
        {
            auto const flow = executeAggregate(
                AggregateMachine { .store = _store, .instance = instance(), .operands = _values },
                instruction);
            if (!flow)
                return std::unexpected { Abrupt { flow.error() } };
            if (*flow == AggregateFlow::Branch)
                return transferToLabel(instruction.a);
            return {};
        }

        // --- Dispatch ---

        /// Applies a binary numeric instruction to the two operands it pops, the right-hand one first.
        [[nodiscard]] std::expected<Value, Trap> binaryNumeric(Opcode opcode)
        {
            auto const rhs = pop();
            auto const lhs = pop();
            return applyBinary(opcode, lhs, rhs);
        }

        /// Applies a comparison to the two operands it pops, the right-hand one first.
        [[nodiscard]] I32 compareNumeric(Opcode opcode)
        {
            auto const rhs = pop();
            auto const lhs = pop();
            return applyCompare(opcode, lhs, rhs);
        }

        /// Applies a wide-arithmetic instruction to the two or four i64 it pops and pushes the
        /// result's low half, then its high half.
        void wideNumeric(Opcode opcode)
        {
            auto const count = binary::signatureInfo(binary::opcodeInfo(opcode).signature).paramCount;
            auto operands = std::array<uint64_t, 4> {};
            for (auto& operand: std::span { operands }.first(count) | std::views::reverse)
                operand = std::get<I64>(pop()).bits;
            auto const [low, high] = applyWide(opcode, std::span { operands }.first(count));
            push(I64 { low });
            push(I64 { high });
        }

        [[nodiscard]] V128 popV128() { return std::get<V128>(pop()); }

        /// Evaluates a SIMD operator by its row in Simd's table on the operands its signature pops.
        /// @return Its result, for the caller to push.
        [[nodiscard]] Value simd(Instruction const& instruction, SimdShape shape)
        {
            auto const opcode = instruction.opcode;
            auto const count = binary::signatureInfo(binary::opcodeInfo(opcode).signature).paramCount;
            auto operands = std::array<Value, 3> {};
            for (auto& operand: std::span { operands }.first(count) | std::views::reverse)
                operand = pop();
            auto const vector = [&](std::size_t index) {
                return std::get<V128>(operands[index]);
            };
            if (numerics::isRelaxed(opcode))
            {
                // Every relaxed operator is unary, binary or ternary, of vectors alone.
                auto vectors = std::array<V128, 3> {};
                for (auto const index: std::views::iota(std::size_t { 0 }, count))
                    vectors.at(index) = vector(index);
                return numerics::evaluateRelaxed(
                    opcode, _relaxed.choiceOf(opcode), std::span<V128 const> { vectors }.first(count));
            }
            switch (shape)
            {
                case SimdShape::Binary: return applySimdBinary(opcode, vector(0), vector(1));
                case SimdShape::Ternary: return applySimdTernary(opcode, vector(0), vector(1), vector(2));
                case SimdShape::Test: return applySimdTest(opcode, vector(0));
                case SimdShape::Shift:
                    return applySimdShift(opcode, vector(0), std::get<I32>(operands[1]).bits);
                case SimdShape::Splat: return splat(opcode, operands[0]);
                case SimdShape::ExtractLane: return extractLane(opcode, vector(0), instruction.lane);
                case SimdShape::ReplaceLane:
                    return replaceLane(opcode, vector(0), instruction.lane, operands[1]);
                case SimdShape::Unary:
                case SimdShape::None: break;
            }
            // Unary. None never comes here, as execute() passes table rows only; were it to,
            // applySimdUnary's precondition check would stop it.
            return applySimdUnary(opcode, vector(0));
        }

        /// Executes i8x16.shuffle on the two vectors it pops.
        void shuffleBytes(Instruction const& instruction)
        {
            auto const b = popV128();
            auto const a = popV128();
            push(reference::shuffle(a, b, binary::v128LiteralOf(*instance().module, instruction)));
        }

        /// Executes a numeric instruction by its row in Numerics' table.
        [[nodiscard]] Step numeric(Opcode opcode, NumericShape shape)
        {
            auto const pushResult = [this](Value value) {
                push(value);
            };
            switch (shape)
            {
                case NumericShape::Unary: return applyUnary(opcode, pop()).transform(pushResult);
                case NumericShape::Test: push(applyTest(opcode, pop())); return {};
                case NumericShape::Binary: return binaryNumeric(opcode).transform(pushResult);
                case NumericShape::Compare: push(compareNumeric(opcode)); return {};
                case NumericShape::Wide: wideNumeric(opcode); return {};
                case NumericShape::None: break; // uncovered(numeric-shape-none)
            }
            // uncovered-begin(numeric-shape-none)
            core::todo(binary::opcodeInfo(opcode).text);
        }
        // uncovered-end(numeric-shape-none)

        /// Executes one instruction of the current frame, whose pc points past it already. Kept in run()'s
        /// loop, its one caller: out of line, as Clang put it once the threads instructions had grown it,
        /// every instruction paid for a call and its saved registers, a third more instructions in all
        /// (#237).
        [[nodiscard]] ISOLINE_RUNTIME_BULK Step execute(Instruction const& instruction)
        {
            auto const opcode = instruction.opcode;
            if (auto const shape = numericShape(opcode); shape != NumericShape::None)
                return numeric(opcode, shape);
            if (auto const shape = simdShape(opcode); shape != SimdShape::None)
            {
                push(simd(instruction, shape));
                return {};
            }
            if (auto const* row = binary::memoryAccessOf(opcode))
                return accessMemory(*row, instruction);

            switch (opcode)
            {
                // Control
                case Opcode::Unreachable: return trap(TrapCode::Unreachable);
                case Opcode::Nop: return {};
                case Opcode::Block: enter(instruction, LabelKind::Block); return {};
                case Opcode::Loop: enter(instruction, LabelKind::Loop); return {};
                case Opcode::If: return ifThen(instruction);
                case Opcode::Else: frame().pc = instruction.endIndex; return {};
                case Opcode::TryTable: enter(instruction, LabelKind::TryTable); return {};
                case Opcode::Throw: return throwException(instruction);
                case Opcode::ThrowRef: return throwReference();
                case Opcode::End: end(); return {};
                case Opcode::Br: return transferToLabel(instruction.a);
                case Opcode::BrIf:
                    if (popI32() != 0)
                        return transferToLabel(instruction.a);
                    return {};
                case Opcode::BrOnNull: {
                    auto const reference = popRef();
                    if (reference.kind == RefKind::Null)
                        return transferToLabel(instruction.a);
                    push(reference);
                    return {};
                }
                case Opcode::BrOnNonNull:
                    // A reference branches as its label's last value; a null falls through without it.
                    if (auto const reference = popRef(); reference.kind != RefKind::Null)
                    {
                        push(reference);
                        return transferToLabel(instruction.a);
                    }
                    return {};
                case Opcode::BrTable: return branchTable(instruction);
                case Opcode::Return: doReturn(); return {};
                case Opcode::Call:
                    return enterCallee(instance().functions.at(instruction.a), callerInstance());
                case Opcode::CallIndirect:
                    return indirectCallee(instruction).and_then([this](FuncAddr callee) {
                        return enterCallee(callee, callerInstance());
                    });
                case Opcode::CallRef:
                    return referencedCallee().and_then(
                        [this](FuncAddr callee) { return enterCallee(callee, callerInstance()); });
                case Opcode::ReturnCall: return tailCall(instance().functions.at(instruction.a));
                case Opcode::ReturnCallIndirect:
                    return indirectCallee(instruction).and_then([this](FuncAddr callee) {
                        return tailCall(callee);
                    });
                case Opcode::ReturnCallRef:
                    return referencedCallee().and_then([this](FuncAddr callee) { return tailCall(callee); });

                // Parametric
                case Opcode::Drop: static_cast<void>(pop()); return {};
                case Opcode::Select:
                case Opcode::SelectTyped: {
                    auto const condition = popI32();
                    auto const second = pop();
                    auto const first = pop();
                    push(condition != 0 ? first : second);
                    return {};
                }

                // Variables
                case Opcode::LocalGet: push(_locals.at(frame().localsBase + instruction.a)); return {};
                case Opcode::LocalSet: {
                    auto const value = pop();
                    _locals.at(frame().localsBase + instruction.a) = value;
                    return {};
                }
                case Opcode::LocalTee:
                    _locals.at(frame().localsBase + instruction.a) = _values.back();
                    return {};
                case Opcode::GlobalGet:
                    push(_store.global(instance().globals.at(instruction.a)).value());
                    return {};
                case Opcode::GlobalSet: {
                    auto const value = pop();
                    _store.global(instance().globals.at(instruction.a)).assign(value);
                    return {};
                }

                // Tables
                case Opcode::TableGet: return tableGet(instruction);
                case Opcode::TableSet: return tableSet(instruction);
                case Opcode::TableSize: tableSize(instruction); return {};
                case Opcode::TableGrow: tableGrow(instruction); return {};
                case Opcode::TableFill: return tableFill(instruction);
                case Opcode::TableCopy: return tableCopy(instruction);
                case Opcode::TableInit: return tableInit(instruction);
                case Opcode::ElemDrop: instance().elements.at(instruction.a).reset(); return {};

                // Memory
                case Opcode::MemorySize: memorySize(instruction); return {};
                case Opcode::MemoryGrow: memoryGrow(instruction); return {};
                case Opcode::MemoryFill: return memoryFill(instruction);
                case Opcode::MemoryCopy: return memoryCopy(instruction);
                case Opcode::MemoryInit: return memoryInit(instruction);
                case Opcode::DataDrop: instance().data.at(instruction.a).reset(); return {};
                case Opcode::MemoryAtomicNotify: return atomicNotify(instruction);
                case Opcode::MemoryAtomicWait32:
                case Opcode::MemoryAtomicWait64: return atomicWait(instruction);
                case Opcode::AtomicFence: return atomicFence();

                // References
                case Opcode::RefNull: push(nullOf(instruction, instance().module->types)); return {};
                case Opcode::RefIsNull: push(I32 { popRef().kind == RefKind::Null ? 1U : 0U }); return {};
                case Opcode::RefFunc: push(functionReference(instance(), instruction.a)); return {};
                case Opcode::RefAsNonNull:
                    // A non-null reference stays where it is, only its static type narrowed.
                    if (std::get<Ref>(_values.back()).kind == RefKind::Null)
                        return trap(TrapCode::NullReference);
                    return {};

                // Vectors
                case Opcode::I8x16Shuffle: shuffleBytes(instruction); return {};

                // Constants, atomic accesses and GC instructions, asked for last, so that no other
                // instruction pays for the asking.
                default:
                    if (auto const constant = constantOf(*instance().module, instruction))
                    {
                        push(*constant);
                        return {};
                    }
                    if (auto const* row = binary::atomicAccessOf(opcode))
                        return atomicAccess(*row, instruction);
                    if (isAggregate(opcode))
                        return aggregate(instruction);
                    break; // uncovered(execute-default)
            }
            // uncovered-begin(execute-default)
            // Every instruction validation admits has a case above or a table row, which
            // Opcode.everyRowDecodes holds every row of the opcode table to by running it.
            core::todo(binary::opcodeInfo(opcode).text);
        }
        // uncovered-end(execute-default)

        Store& _store;
        runtime::ICodeExecutor& _executor;
        uint32_t& _depth;
        IMemoryWriteObserver* _writes;                 ///< Told of every memory write; null outside tests.
        IInstructionObserver* _instructions;           ///< Told of every instruction; null outside tests.
        numerics::RelaxedChoicePolicy const& _relaxed; ///< The choice each relaxed SIMD operator computes.
        std::vector<Value> _values;
        std::vector<Value> _locals;
        std::vector<Label> _labels;
        std::vector<Frame> _frames;
        /// What _attention is while a frame is left: Needed for an observer.
        Attention _attentionInFrames = _instructions == nullptr ? Attention::None : Attention::Needed;
        Attention _attention = Attention::Needed;                      ///< Needed whenever no frame is left.
        NewestFrameAt _newestFrameAt = NewestFrameAt::PastInstruction; ///< What position() reads its pc by.
        garbagecollection::RootSourceRegistration _rootsRegistration;  ///< Last, so that it ends first.
    };
} // namespace

std::expected<void, Abrupt> ReferenceInterpreter::invoke(Store& store,
                                                         FuncAddr function,
                                                         std::span<Value const> const& args,
                                                         std::span<Value> const& results)
{
    // Float results are the spec's only in the default floating-point environment, which the
    // invocation's scope establishes (runtime::FloatEnvironmentScope), as the scope reads it.
    assert(runtime::hostRoundingMode(runtime::libraryRoundingMode(), runtime::readFloatControl())
           == FE_TONEAREST);
    // The invocation's scope, its nesting limit and its step budget, is the entry's to open.
    Require(store.invocationDepth() > 0);
    return Machine { store, *this, _depth, _writes, _instructions, _relaxed }.run(function, args, results);
}

} // namespace isoline::reference
