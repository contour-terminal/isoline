// SPDX-License-Identifier: Apache-2.0
#include "SteppingHandler.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "StateTrace.hpp"
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggerAccess.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::spectest
{

namespace
{
    using debug::DebugError;
    using debug::DebugValue;
    using debug::FrameKind;
    using debug::PausedGuest;
    using runtime::IDebuggedInvocation;
    using runtime::Ref;
    using runtime::RefKind;
    using runtime::Value;

    /// Whether @p kind is an object's, which the client gets a handle to.
    [[nodiscard]] bool isObject(RefKind kind) noexcept
    {
        return kind == RefKind::Struct || kind == RefKind::Array;
    }

    /// How many frames are listed at a stop on average: a stack of more is listed at some stops alone, as its
    /// list is put together anew at each.
    constexpr auto FramesListed = std::size_t { 8 };

    /// How many of a deep stack's newest frames are checked at every stop.
    constexpr auto NewestFramesChecked = std::size_t { 4 };

    /// A number that @p ordinal decides, without a period: splitmix64's.
    [[nodiscard]] uint64_t scattered(uint64_t ordinal) noexcept
    {
        auto word = (ordinal + 1) * 0x9E37'79B9'7F4A'7C15;
        word = (word ^ (word >> 30U)) * 0xBF58'476D'1CE4'E5B9;
        word = (word ^ (word >> 27U)) * 0x94D0'49BB'1331'11EB;
        return word ^ (word >> 31U);
    }

    /// Compares what a paused guest shows of one stop with what its engine does.
    class StopCheck
    {
      public:
        /// @param guest The guest.
        /// @param planted What is to look wrong, for a test; nothing otherwise.
        StopCheck(PausedGuest& guest, std::optional<PlantedFault> planted):
            _guest { guest }, _runtime { api::testing::runtimeOf(guest.store()) }, _planted { planted }
        {
        }

        /// Checks the frames that @p sweep names, and the exception about to be thrown.
        /// @param ordinal Which stop it is: a deep stack is listed at some alone, as it is put together anew
        ///        at each.
        /// @return What is wrong first; nothing where all is right.
        [[nodiscard]] std::optional<std::string> run(StackSweep& sweep, uint64_t ordinal)
        {
            auto const invocations = debug::testing::DebuggerAccess::invocationsOf(_guest);
            auto count = std::size_t { 0 };
            for (auto const* const invocation: invocations)
                count += invocation->frameCount();
            sweep.advance(count);
            // By a number that has no period, as a loop has.
            auto const isListed = scattered(ordinal) % (1 + (count / FramesListed)) == 0;
            if (isListed)
                checkPositions(invocations);
            // The client counts the host functions between the invocations as frames too.
            auto running = invocations.begin();
            auto above = std::size_t { 0 };
            auto hosts = uint32_t { 0 };
            sweep.forEach(count, [&](std::size_t place) {
                // Of a deep stack's newest frames the first few alone: each value is converted alike, and
                // StateTrace reads the others.
                if (_wrong
                    || (count > WholeStackFrames && place >= NewestFramesChecked && place < NewestFramesRead))
                    return;
                while (place >= above + (*running)->frameCount())
                {
                    above += (*running)->frameCount();
                    ++running;
                    ++hosts;
                }
                checkValues(
                    **running, static_cast<uint32_t>(place - above), static_cast<uint32_t>(place) + hosts);
            });
            if (_wrong)
                return std::move(_wrong);
            checkThrown();
            return std::move(_wrong);
        }

        /// How many values it read.
        [[nodiscard]] uint64_t valuesRead() const noexcept { return _valuesRead; }

      private:
        /// Checks the whole list of frames.
        void checkPositions(std::span<IDebuggedInvocation* const> invocations)
        {
            auto expected = std::vector<debug::FrameInfo> {};
            for (auto const* const invocation: invocations)
            {
                if (invocation != invocations.front())
                    expected.push_back({ .kind = FrameKind::Host });
                for (auto const frame: std::views::iota(uint32_t { 0 }, invocation->frameCount()))
                {
                    auto const position = invocation->position(frame);
                    auto const& module = *_runtime.moduleInstance(position.instance).module;
                    auto const imported =
                        static_cast<uint32_t>(module.importedCount(binary::ExternKind::Func));
                    expected.push_back(
                        { .kind = FrameKind::Wasm,
                          .instance = position.instance,
                          .location = { .function = imported + position.codeIndex,
                                        .offset = module.code.at(position.codeIndex)
                                                      .instructionOffsets.at(position.instruction) } });
                }
            }
            auto const shown = _guest.frames();
            auto const [right, wrong] = std::ranges::mismatch(expected, shown);
            if (right != expected.end() || wrong != shown.end())
                _wrong = std::format("the position of frame {} of {}",
                                     std::ranges::distance(expected.begin(), right),
                                     expected.size());
        }

        void checkValues(IDebuggedInvocation const& invocation, uint32_t frame, uint32_t shown)
        {
            // The handles end here, so that a deep stack never takes more than the store has.
            auto const scope = api::RootScope { _guest.store() };
            invocation.readLocals(frame, _values);
            check(_guest.locals(shown), "local", shown);
            if (_wrong)
                return;
            auto const operands = _guest.operands(shown);
            if (!invocation.hasOperands(frame))
            {
                if (operands.has_value() || operands.error() != DebugError::NotOffered)
                    _wrong = std::format("frame {} shows operands it does not have", shown);
                return;
            }
            invocation.readOperands(frame, _values);
            check(operands, "operand", shown);
        }

        /// Checks what is thrown, and that the stop is reported as a throw where, and only where, the engine
        /// is before one.
        void checkThrown()
        {
            auto const payload = _guest.thrownPayload();
            auto const isTrap = _guest.reason() == debug::StopReason::Trap;
            // The engine says so before an instruction alone.
            auto const tag = isTrap ? std::nullopt : newest().thrownTag();
            auto thrown = _guest.thrown();
            auto isThrow = _guest.reason() == debug::StopReason::Throw;
            if (_planted == PlantedFault::WrongReason)
                isThrow = !isThrow;
            if (isThrow != tag.has_value() || thrown.has_value() != tag.has_value())
            {
                _wrong = tag ? "a throw is not reported as one" : "a throw is reported where there is none";
                return;
            }
            if (!thrown)
            {
                if (payload.has_value() || payload.error() != DebugError::NotOffered)
                    _wrong = "an exception is shown where none is thrown";
                return;
            }
            if (*tag != thrown->tag)
            {
                _wrong = "the tag of what is thrown";
                return;
            }
            newest().readOperands(0, _values);
            if (thrown->instruction == debug::ThrowInstruction::ThrowRef)
            {
                auto const* const exception = _values.empty() ? nullptr : std::get_if<Ref>(&_values.back());
                if (exception == nullptr || !_runtime.isLiveException(exception->address))
                {
                    _wrong = "the engine throws no exception of the store";
                    return;
                }
                _values = _runtime.exception(exception->address).payload;
            }
            else
            {
                auto const count = _runtime.type(_runtime.tag(thrown->tag).typeId).params.size();
                if (count > _values.size())
                {
                    _wrong = "the engine has too few operands for what is thrown";
                    return;
                }
                _values.erase(_values.begin(), _values.end() - static_cast<std::ptrdiff_t>(count));
            }
            check(payload, "thrown value", 0);
        }

        /// The invocation that stopped.
        [[nodiscard]] IDebuggedInvocation const& newest() const
        {
            return *debug::testing::DebuggerAccess::invocationsOf(_guest).front();
        }

        /// Checks @p shown, each a @p what of frame @p frame, against _values.
        void check(std::expected<std::vector<DebugValue>, DebugError> const& shown,
                   std::string_view what,
                   uint32_t frame)
        {
            _valuesRead += _values.size();
            if (!shown)
            {
                _wrong = std::format("the {}s of frame {} are refused, error {}",
                                     what,
                                     frame,
                                     std::to_underlying(shown.error()));
                return;
            }
            if (shown->size() != _values.size())
            {
                _wrong =
                    std::format("frame {} shows {} {}s, not {}", frame, shown->size(), what, _values.size());
                return;
            }
            for (auto const index: std::views::iota(std::size_t { 0 }, _values.size()))
                if (!agree((*shown)[index], _values[index]) || _planted == PlantedFault::WrongValue)
                {
                    _wrong = std::format("{} {} of frame {}", what, index, frame);
                    return;
                }
        }

        /// Whether @p shown is @p value of an exception's payload: a number, or a reference of its kind.
        [[nodiscard]] static bool agreeInPayload(DebugValue const& shown, Value const& value)
        {
            auto const* const reference = std::get_if<Ref>(&value);
            if (reference == nullptr)
                return shown == DebugValue { value };
            if (reference->kind == RefKind::Exn)
                return std::holds_alternative<debug::BorrowedException>(shown);
            auto const* const plain = std::get_if<api::Value>(&shown);
            auto const* const other = plain == nullptr ? nullptr : std::get_if<Ref>(plain);
            return other != nullptr && other->kind == reference->kind;
        }

        /// Whether @p shown is @p value: an object's handle names it, and an exception lent has its tag and
        /// carries as many values, the numbers among them equal.
        [[nodiscard]] bool agree(DebugValue const& shown, Value const& value)
        {
            auto const* const reference = std::get_if<Ref>(&value);
            if (reference != nullptr && reference->kind == RefKind::Exn)
            {
                auto const* const lent = std::get_if<debug::BorrowedException>(&shown);
                if (lent == nullptr)
                    return false;
                if (!_runtime.isLiveException(reference->address))
                    return false;
                auto const info = _guest.exception(*lent);
                auto const& exception = _runtime.exception(reference->address);
                return info && info->tag == exception.tag
                       && std::ranges::equal(info->payload, exception.payload, &agreeInPayload);
            }
            auto const* const plain = std::get_if<api::Value>(&shown);
            if (plain == nullptr)
                return false;
            if (reference == nullptr || !isObject(reference->kind))
                return *plain == value;
            auto const* const handle = std::get_if<Ref>(plain);
            return handle != nullptr && handle->kind == reference->kind
                   && api::testing::RuntimeAccess::objectOf(_guest.store(), *handle) == *reference;
        }

        PausedGuest& _guest;
        runtime::Store& _runtime;
        std::optional<PlantedFault> _planted;
        std::vector<Value> _values; ///< What the engine shows.
        uint64_t _valuesRead = 0;
        std::optional<std::string> _wrong; ///< What is wrong first.
    };
} // namespace

void SteppingReport::add(StopCounts const& counts,
                         uint64_t read,
                         ReadingBound bound,
                         std::optional<std::string> wrong)
{
    auto const lock = std::scoped_lock { _mutex };
    _counts.instructions += counts.instructions;
    _counts.entries += counts.entries;
    _counts.throws += counts.throws;
    _counts.traps += counts.traps;
    _read += read;
    if (_bound == ReadingBound::None)
        _bound = bound;
    if (!_wrong)
        _wrong = std::move(wrong);
}

debug::Resume SteppingHandler::onStop(PausedGuest& guest)
{
    constexpr auto Onwards = debug::ResumeKind::StepIn;
    auto& store = api::testing::runtimeOf(guest.store());
    // A trap may leave a collection paused; reading completes it, as a client's does.
    if (_atStop == AtStop::Collect && !store.isCollectionPaused())
        collectAtStop(store);
    auto const isTrap = guest.reason() == debug::StopReason::Trap;
    auto const planted = !isTrap && _plant && _plant->stop == _counts.instructions
                             ? std::optional { std::exchange(_plant, std::nullopt)->fault }
                             : std::nullopt;
    if (planted == PlantedFault::LostStop)
        return { .kind = Onwards };
    if ((_sampler.next(_valuesRead) || planted) && !_wrong)
    {
        // The engine's own values are read beside the guest's, so once no collection is paused.
        std::ignore = store.completePausedCollection(garbagecollection::PollMode::None);
        auto check = StopCheck { guest, planted };
        if (auto wrong = check.run(_sweep, _read))
            _wrong = std::format("stop {}: {}", _counts.instructions, *wrong);
        ++_read;
        _valuesRead += check.valuesRead();
    }
    ++(isTrap ? _counts.traps : _counts.instructions);
    if (guest.reason() == debug::StopReason::Throw)
        ++_counts.throws;
    if (guest.reason() == debug::StopReason::Entry && planted != PlantedFault::LostEntry)
        ++_counts.entries;
    return { .kind = Onwards };
}

} // namespace isoline::spectest
