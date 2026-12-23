// SPDX-License-Identifier: Apache-2.0
#include "StateTrace.hpp"

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::spectest
{

namespace
{
    using runtime::IDebuggedInvocation;
    using runtime::Ref;
    using runtime::RefKind;
    using runtime::Store;
    using runtime::Value;

    // --- What a reference refers to -----------------------------------------------------------

    /// What a reference's address names, as two engines agree on it.
    enum class Referent : uint8_t
    {
        Nothing, ///< The null reference.
        Number,  ///< The address itself: an i31's payload, a function's or a host object's address.
        Tag,     ///< An exception, by its tag.
        Object,  ///< A struct, by its TypeId, or an array, by its TypeId and its length.
        Dangling ///< No exception or object of the store: a wrong value.
    };

    /// A reference, as a digest and a text read it.
    struct ReferenceSummary
    {
        Referent referent = Referent::Nothing; ///< What it refers to.
        uint32_t first = 0;                    ///< The number, the tag, or the TypeId.
        uint32_t length = 0;                   ///< An array's length.
    };

    /// The object at @p reference, a struct's or an array's.
    [[nodiscard]] ReferenceSummary summaryOfObject(Store& store, Ref const& reference)
    {
        auto const type = store.objectTypeAt(reference.address);
        if (!type)
            return { .referent = Referent::Dangling };
        auto const isArray = std::holds_alternative<binary::ArrayType>(store.subType(*type).composite);
        if (isArray != (reference.kind == RefKind::Array))
            return { .referent = Referent::Dangling, .first = *type };
        auto length = uint32_t { 0 };
        if (isArray)
            std::memcpy(&length,
                        store.objectAt(reference.address) + garbagecollection::ArrayLengthOffset,
                        sizeof(length));
        return { .referent = Referent::Object, .first = *type, .length = length };
    }

    [[nodiscard]] ReferenceSummary summaryOf(Store& store, Ref const& reference)
    {
        switch (reference.kind)
        {
            case RefKind::Null: return {};
            case RefKind::Func:
            case RefKind::Extern:
            case RefKind::I31: return { .referent = Referent::Number, .first = reference.address };
            case RefKind::Exn:
                if (!store.isLiveException(reference.address))
                    return { .referent = Referent::Dangling };
                return { .referent = Referent::Tag, .first = store.exception(reference.address).tag };
            case RefKind::Struct:
            case RefKind::Array: return summaryOfObject(store, reference);
        }
        return { .referent = Referent::Dangling };
    }

    // --- Digests ------------------------------------------------------------------------------

    /// A digest of 64-bit words, in their order.
    class Digest
    {
      public:
        void add(uint64_t word) noexcept
        {
            // The finalizer of splitmix64 over the word and what came before it: every bit of either reaches
            // every bit of the state.
            constexpr auto Increment = uint64_t { 0x9E37'79B9'7F4A'7C15 };
            constexpr auto First = uint64_t { 0xBF58'476D'1CE4'E5B9 };
            constexpr auto Second = uint64_t { 0x94D0'49BB'1331'11EB };
            _state = (_state ^ word) + Increment;
            _state = (_state ^ (_state >> 30U)) * First;
            _state = (_state ^ (_state >> 27U)) * Second;
            _state ^= _state >> 31U;
        }

        [[nodiscard]] uint64_t value() const noexcept { return _state; }

      private:
        uint64_t _state = 0;
    };

    void addValue(Digest& digest, Store& store, Value const& value)
    {
        digest.add(value.index());
        std::visit(
            [&]<typename T>(T const& held) {
                if constexpr (std::is_same_v<T, Ref>)
                {
                    auto const summary = summaryOf(store, held);
                    digest.add(uint64_t { std::to_underlying(held.kind) }
                               | (uint64_t { std::to_underlying(held.heap.kind) } << 8U)
                               | (uint64_t { std::to_underlying(summary.referent) } << 16U)
                               | (uint64_t { held.heap.typeIndex } << 32U));
                    digest.add(uint64_t { summary.first } | (uint64_t { summary.length } << 32U));
                }
                else if constexpr (std::is_same_v<T, runtime::V128>)
                {
                    digest.add(held.lanes[0]);
                    digest.add(held.lanes[1]);
                }
                else
                    digest.add(held.bits);
            },
            value);
    }

    /// Adds @p values, and how many they are.
    void addValues(Digest& digest, Store& store, std::span<Value const> values)
    {
        digest.add(values.size());
        for (auto const& value: values)
            addValue(digest, store, value);
    }

    // --- Text ---------------------------------------------------------------------------------

    /// @p reference as text: its kind, the heap that views it, and what it refers to.
    [[nodiscard]] std::string describe(Store& store, Ref const& reference)
    {
        constexpr auto Kinds =
            std::to_array<std::string_view>({ "null", "func", "extern", "exn", "struct", "array", "i31" });
        static_assert(Kinds.size() == std::to_underlying(runtime::LastRefKind) + 1);
        auto const kind = std::to_underlying(reference.kind);
        auto const name = kind < Kinds.size() ? Kinds.at(kind) : std::string_view { "?" };
        auto const summary = summaryOf(store, reference);
        auto const what = [&]() -> std::string {
            switch (summary.referent)
            {
                case Referent::Nothing: return {};
                case Referent::Number: return std::format(" {}", summary.first);
                case Referent::Tag: return std::format(" of tag {}", summary.first);
                case Referent::Object:
                    return reference.kind == RefKind::Array
                               ? std::format(" of type {}, length {}", summary.first, summary.length)
                               : std::format(" of type {}", summary.first);
                case Referent::Dangling: break;
            }
            return std::format(" at {}, which is none of the store's", reference.address);
        }();
        return std::format("ref.{}{} (heap {}:{})",
                           name,
                           what,
                           std::to_underlying(reference.heap.kind),
                           reference.heap.typeIndex);
    }

    [[nodiscard]] std::string describe(Store& store, Value const& value)
    {
        return std::visit(
            [&]<typename T>(T const& held) -> std::string {
                if constexpr (std::is_same_v<T, Ref>)
                    return describe(store, held);
                else if constexpr (std::is_same_v<T, runtime::V128>)
                    return std::format("v128:0x{:016x}'{:016x}", held.lanes[1], held.lanes[0]);
                else if constexpr (std::is_same_v<T, runtime::I32>)
                    return std::format("i32:0x{:x}", held.bits);
                else if constexpr (std::is_same_v<T, runtime::I64>)
                    return std::format("i64:0x{:x}", held.bits);
                else if constexpr (std::is_same_v<T, runtime::F32>)
                    return std::format("f32:0x{:08x}", held.bits);
                else
                {
                    static_assert(std::is_same_v<T, runtime::F64>, "every Value alternative has a text");
                    return std::format("f64:0x{:016x}", held.bits);
                }
            },
            value);
    }

    [[nodiscard]] std::string describe(Store& store, std::span<Value const> values)
    {
        auto text = std::string {};
        for (auto const& value: values)
            text += std::format("{}{}", text.empty() ? "" : ", ", describe(store, value));
        return text.empty() ? "none" : text;
    }

    /// The name of the instruction at @p position, or what of the position names nothing.
    [[nodiscard]] std::string_view instructionAt(Store const& store, runtime::DebugPosition const& position)
    {
        if (position.instance >= store.moduleInstanceCount())
            return "no such instance";
        auto const& instance = store.moduleInstance(position.instance);
        if (instance.module == nullptr || position.codeIndex >= instance.module->code.size())
            return "no such function";
        auto const& body = instance.module->code[position.codeIndex].body;
        if (position.instruction >= body.size())
            return "no such instruction";
        return binary::opcodeInfo(body[position.instruction].opcode).text;
    }

    // --- Finding the first difference ---------------------------------------------------------

    /// The index of the first item @p left and @p right do not share; nullopt where they are equal.
    [[nodiscard]] std::optional<uint64_t> firstDifference(std::span<uint64_t const> left,
                                                          std::span<uint64_t const> right)
    {
        auto const [inLeft, inRight] = std::ranges::mismatch(left, right);
        if (inLeft == left.end() && inRight == right.end())
            return std::nullopt;
        return static_cast<uint64_t>(std::ranges::distance(left.begin(), inLeft));
    }

    /// The trace of @p run.
    [[nodiscard]] StateTrace traceOf(TracedRun const& run,
                                     TraceOptions const& options,
                                     TraceFocus const& focus)
    {
        auto trace = StateTrace { options, focus };
        run(trace);
        return trace;
    }

    /// The state @p run is in at the @p stop-th stop it reads, or that it had ended.
    [[nodiscard]] std::string stateAt(TracedRun const& run, TraceOptions const& options, uint64_t stop)
    {
        auto const trace = traceOf(run, options, TraceFocus { .stop = stop });
        return trace.text().empty() ? std::format("the guest had ended, after {} stops\n", trace.stops())
                                    : trace.text();
    }
} // namespace

StateTrace::StateTrace(TraceOptions const& options, TraceFocus const& focus):
    _options { options }, _focus { focus }
{
    Require(options.sample != 0);
}

void StateTrace::note(IDebuggedInvocation const& invocation, uint32_t below)
{
    // Every invocation's first instruction is told of. So one noted above these frames has ended, or lost its
    // last frame to a host function's tail call, which left it none to read; and one noted below them runs.
    while (!_running.empty() && _running.back().below >= below)
        _running.pop_back();
    _running.push_back(Running { .invocation = &invocation, .below = below });
}

void StateTrace::stopped(Store& store, IDebuggedInvocation const& invocation, uint32_t depth)
{
    // The one that stopped has a frame, and the depth counts it.
    Require(invocation.frameCount() > 0 && depth >= invocation.frameCount());
    note(invocation, depth - invocation.frameCount());
    if (_stops++ % _options.sample != 0)
        return;
    auto const block = _read / StopsPerBlock;
    if (block == _blocks.size())
        _blocks.push_back(0);
    auto const digest = digestOf(store, depth);
    auto folded = Digest {};
    folded.add(_blocks.back());
    folded.add(digest);
    _blocks.back() = folded.value();
    if (_focus.block == block)
        _digests.push_back(digest);
    if (_focus.stop == _read)
        _text = textOf(store, depth);
    ++_read;
}

template <typename Visit>
void StateTrace::forEachFrameRead(Visit const& visit) const
{
    auto count = std::size_t { 0 };
    for (auto const& running: _running)
        count += running.invocation->frameCount();
    auto place = std::size_t { 0 };
    for (auto const& running: _running | std::views::reverse)
        for (auto const frame: std::views::iota(uint32_t { 0 }, running.invocation->frameCount()))
        {
            if (readsFrame(place, count, _read))
                visit(place, FrameOf { .invocation = running.invocation, .frame = frame });
            ++place;
        }
}

uint64_t StateTrace::digestOf(Store& store, uint32_t depth)
{
    auto digest = Digest {};
    digest.add(depth);
    forEachFrameRead([&](std::size_t place, FrameOf const& of) {
        digest.add(place);
        auto const position = of.invocation->position(of.frame);
        digest.add(position.instance);
        digest.add((uint64_t { position.codeIndex } << 32U) | position.instruction);
        if (_options.parts == StateParts::Positions)
            return;
        of.invocation->readLocals(of.frame, _values);
        addValues(digest, store, _values);
        of.invocation->readOperands(of.frame, _values);
        addValues(digest, store, _values);
    });
    return digest.value();
}

std::string StateTrace::textOf(Store& store, uint32_t depth)
{
    auto text = std::format("depth {}\n", depth);
    forEachFrameRead([&](std::size_t place, FrameOf const& of) {
        auto const position = of.invocation->position(of.frame);
        text += std::format("  frame {}: instance {}, function {} of its code, instruction {} ({})\n",
                            place,
                            position.instance,
                            position.codeIndex,
                            position.instruction,
                            instructionAt(store, position));
        if (_options.parts == StateParts::Positions)
            return;
        of.invocation->readLocals(of.frame, _values);
        text += std::format("    locals: {}\n", describe(store, std::span<Value const> { _values }));
        of.invocation->readOperands(of.frame, _values);
        text += std::format("    operands: {}\n", describe(store, std::span<Value const> { _values }));
    });
    return text;
}

std::expected<uint64_t, TraceDifference> compareStates(TracedRun const& expected,
                                                       TracedRun const& actual,
                                                       TraceOptions const& options)
{
    auto const right = traceOf(actual, options, {});
    auto const left = traceOf(expected, options, {});
    auto const block = firstDifference(left.blocks(), right.blocks());
    if (!block && left.stops() == right.stops())
        return left.read();

    // Without a block that differs only the count does, by stops the sample left out.
    if (!block)
        return std::unexpected { TraceDifference {
            .stop = std::min(left.stops(), right.stops()),
            .expected = std::format("the guest ended after {} stops\n", left.stops()),
            .actual = std::format("the guest ended after {} stops\n", right.stops()) } };
    auto const focus = TraceFocus { .block = block };
    auto const within = firstDifference(traceOf(expected, options, focus).digests(),
                                        traceOf(actual, options, focus).digests());
    if (!within)
    {
        auto const lost =
            std::string { "a state that differed in the block of stops from here, but not again\n" };
        return std::unexpected { TraceDifference {
            .stop = *block * StopsPerBlock * options.sample, .expected = lost, .actual = lost } };
    }
    auto const stop = (*block * StopsPerBlock) + *within;
    return std::unexpected { TraceDifference { .stop = stop * options.sample,
                                               .expected = stateAt(expected, options, stop),
                                               .actual = stateAt(actual, options, stop) } };
}

} // namespace isoline::spectest
