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

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/StoredValues.hpp>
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
        auto const& composite = store.subType(*type).composite;
        auto const isArray = std::holds_alternative<binary::ArrayType>(composite);
        if (reference.kind == RefKind::Array ? !isArray
                                             : !std::holds_alternative<binary::StructType>(composite))
            return { .referent = Referent::Dangling, .first = *type };
        // A word inside an object can pass for a header, whose object then need not lie in the heap.
        auto const* const object = store.objectAt(reference.address);
        auto const window = store.heapWindow();
        auto const left = window.bound - (reference.address - window.start);
        auto const& layout = store.objectLayouts().layoutOf(*type);
        if (layout.fixedBytes > left || garbagecollection::objectBytes(layout, object) > left)
            return { .referent = Referent::Dangling, .first = *type };
        auto length = uint32_t { 0 };
        if (isArray)
            std::memcpy(&length, object + garbagecollection::ArrayLengthOffset, sizeof(length));
        return { .referent = Referent::Object, .first = *type, .length = length };
    }

    /// How many of an array's first elements, and how many of its last, are read, and how many of the values
    /// an exception carries.
    constexpr auto ElementsRead = uint32_t { 8 };

    /// Calls @p visit with what @p reference refers to holds, of @p summary: a struct's fields, an array's
    /// first and last ElementsRead elements, a packed one as an i32, or the first ElementsRead values an
    /// exception carries.
    template <typename Visit>
    void forEachHeld(Store& store, Ref const& reference, ReferenceSummary const& summary, Visit const& visit)
    {
        if (summary.referent == Referent::Tag)
        {
            for (auto const& value:
                 store.exception(reference.address).payload | std::views::take(ElementsRead))
                visit(value);
            return;
        }
        if (summary.referent != Referent::Object)
            return;
        auto const& type = store.subType(summary.first).composite;
        auto const& layout = store.objectLayouts().layoutOf(summary.first);
        auto const* const object = store.objectAt(reference.address);
        auto const read = [&](uint64_t offset, binary::FieldType const& field) {
            visit(runtime::readStored(
                object + offset, garbagecollection::storageKindOf(field.storage), binary::Extension::Zero));
        };
        if (auto const* const structure = std::get_if<binary::StructType>(&type))
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, structure->fields.size()))
                read(layout.fieldOffsets[index], structure->fields[index]);
            return;
        }
        auto const& element = std::get<binary::ArrayType>(type).element;
        auto const first = std::min(summary.length, ElementsRead);
        auto const last = std::max(first, summary.length - first);
        for (auto const range:
             { std::views::iota(uint32_t { 0 }, first), std::views::iota(last, summary.length) })
            for (auto const index: range)
                read(layout.fixedBytes + (uint64_t { index } * layout.elementBytes), element);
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

    /// Adds @p value but for what a reference refers to: of one, its kind alone, null among them.
    void addBits(Digest& digest, Value const& value)
    {
        digest.add(value.index());
        std::visit(
            [&]<typename T>(T const& held) {
                if constexpr (std::is_same_v<T, Ref>)
                    digest.add(std::to_underlying(held.kind));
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

    /// Adds @p value; a reference by what it refers to, and an object by what it holds besides.
    void addValue(Digest& digest, Store& store, Value const& value)
    {
        addBits(digest, value);
        if (auto const* const held = std::get_if<Ref>(&value))
        {
            auto const summary = summaryOf(store, *held);
            digest.add(uint64_t { std::to_underlying(held->heap.kind) }
                       | (uint64_t { std::to_underlying(summary.referent) } << 8U)
                       | (uint64_t { held->heap.typeIndex } << 32U));
            digest.add(uint64_t { summary.first } | (uint64_t { summary.length } << 32U));
            forEachHeld(store, *held, summary, [&](Value const& inside) { addBits(digest, inside); });
        }
    }

    /// Adds @p values, and how many they are.
    void addValues(Digest& digest, Store& store, std::span<Value const> values)
    {
        digest.add(values.size());
        for (auto const& value: values)
            addValue(digest, store, value);
    }

    /// The digest of @p digest after those of @p before.
    [[nodiscard]] uint64_t folded(uint64_t before, uint64_t digest) noexcept
    {
        auto both = Digest {};
        both.add(before);
        both.add(digest);
        return both.value();
    }

    // --- Text ---------------------------------------------------------------------------------

    /// How a text spells @p kind.
    [[nodiscard]] std::string_view nameOf(RefKind kind) noexcept
    {
        constexpr auto Kinds =
            std::to_array<std::string_view>({ "null", "func", "extern", "exn", "struct", "array", "i31" });
        static_assert(Kinds.size() == std::to_underlying(runtime::LastRefKind) + 1);
        auto const index = std::to_underlying(kind);
        return index < Kinds.size() ? Kinds.at(index) : std::string_view { "?" };
    }

    /// @p value as text, but for what a reference refers to: of one, its kind alone.
    [[nodiscard]] std::string bitsOf(Value const& value)
    {
        return std::visit(
            [&]<typename T>(T const& held) -> std::string {
                if constexpr (std::is_same_v<T, Ref>)
                    return std::format("ref.{}", nameOf(held.kind));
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

    /// @p reference as text: its kind, the heap that views it, what it refers to, and what an object holds.
    [[nodiscard]] std::string describe(Store& store, Ref const& reference)
    {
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
        auto held = std::string {};
        forEachHeld(store, reference, summary, [&](Value const& inside) {
            held += std::format("{}{}", held.empty() ? "" : " ", bitsOf(inside));
        });
        return std::format("ref.{}{}{} (heap {}:{})",
                           nameOf(reference.kind),
                           what,
                           held.empty() ? held : std::format(" [{}]", held),
                           std::to_underlying(reference.heap.kind),
                           reference.heap.typeIndex);
    }

    [[nodiscard]] std::string describe(Store& store, Value const& value)
    {
        auto const* const reference = std::get_if<Ref>(&value);
        return reference == nullptr ? bitsOf(value) : describe(store, *reference);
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

    /// The state in @p trace, that of its TraceFocus::stop, or that the guest had ended.
    [[nodiscard]] std::string stateIn(StateTrace const& trace)
    {
        return trace.text().empty() ? std::format("the guest had ended, after {} stops\n", trace.stops())
                                    : trace.text();
    }
} // namespace

void collectAtStop(Store& store)
{
    // An interrupt may pause it, and the engine completes it as the guest goes on; nothing interrupts these.
    if (store.heap().usedBytes() != 0 || store.liveExceptions() != 0)
        Require(store.collect(garbagecollection::CollectionCause::HostRequest).has_value());
}

StateTrace::StateTrace(TraceOptions const& options, TraceFocus const& focus):
    _options { options }, _focus { focus }, _sampler { options }
{
    Require(options.offset < options.sample);
}

void StateTrace::ended(IDebuggedInvocation const& invocation) noexcept
{
    std::erase(_running, &invocation);
}

void StateTrace::stopped(Store& store, IDebuggedInvocation const& invocation, uint32_t depth)
{
    // Every invocation stops at its first instruction, so before any it calls. That the depth is theirs all
    // together is for the comparison to tell.
    if (_running.empty() || _running.back() != &invocation)
        _running.push_back(&invocation);
    if (!_sampler.next(_valuesRead))
        return;
    _sweep.advance(frameCount());
    auto const block = _read / StopsPerBlock;
    if (block == _blocks.size())
        _blocks.push_back(0);
    auto const digest = digestOf(store, depth);
    _blocks.back() = folded(_blocks.back(), digest);
    _total = folded(_total, digest);
    if (!_focusStop && (_focus.block == block || _focus.stop == _read))
        _focusStop = _sampler.stops() - 1;
    if (_focus.block == block)
        _digests.push_back(digest);
    if (_focus.stop == _read)
        _text = textOf(store, depth);
    ++_read;
}

std::size_t StateTrace::frameCount() const noexcept
{
    auto count = std::size_t { 0 };
    for (auto const* const invocation: _running)
        count += invocation->frameCount();
    return count;
}

template <typename Visit>
void StateTrace::forEachFrameRead(Visit const& visit) const
{
    auto const count = frameCount();
    // The newest invocation whose frames reach to a place, which only grows.
    auto running = _running.rbegin();
    auto above = std::size_t { 0 };
    auto const visitPlace = [&](std::size_t place) {
        while (place >= above + (*running)->frameCount())
        {
            above += (*running)->frameCount();
            ++running;
        }
        visit(place, FrameOf { .invocation = *running, .frame = static_cast<uint32_t>(place - above) });
    };
    if (_options.stack == StackReading::Whole)
        std::ranges::for_each(std::views::iota(std::size_t { 0 }, count), visitPlace);
    else
        _sweep.forEach(count, visitPlace);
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
        _valuesRead += _values.size();
        of.invocation->readOperands(of.frame, _values);
        addValues(digest, store, _values);
        _valuesRead += _values.size();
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

std::string describe(TraceOptions const& options, ReadingBound bound)
{
    switch (bound)
    {
        case ReadingBound::None: break;
        case ReadingBound::Stops:
            return std::format("; every {}th after {} stops", options.sample, options.whole);
        case ReadingBound::Values:
            return std::format("; every {}th after {} values read", options.sample, options.wholeValues);
    }
    return {};
}

std::expected<ComparedStates, TraceDifference> compareStates(TracedRun const& expected,
                                                             TracedRun const& actual,
                                                             TraceOptions const& options)
{
    auto const right = traceOf(actual, options, {});
    auto const left = traceOf(expected, options, {});
    auto const block = firstDifference(left.blocks(), right.blocks());
    if (!block && left.stops() == right.stops())
        return ComparedStates { .stops = left.stops(), .read = left.read(), .bound = left.bound() };

    // Without a block that differs only the count does, by stops the sample left out.
    if (!block)
        return std::unexpected { TraceDifference {
            .stop = std::min(left.stops(), right.stops()),
            .expected = std::format("the guest ended after {} stops\n", left.stops()),
            .actual = std::format("the guest ended after {} stops\n", right.stops()) } };
    auto const focus = TraceFocus { .block = block };
    auto const leftBlock = traceOf(expected, options, focus);
    auto const rightBlock = traceOf(actual, options, focus);
    auto const within = firstDifference(leftBlock.digests(), rightBlock.digests());
    if (!within)
    {
        auto const lost =
            std::string { "a state that differed in the block of stops from here, but not again\n" };
        return std::unexpected { TraceDifference {
            .stop = leftBlock.focusStop().value_or(leftBlock.stops()), .expected = lost, .actual = lost } };
    }
    auto const stop = TraceFocus { .stop = (*block * StopsPerBlock) + *within };
    auto const leftThere = traceOf(expected, options, stop);
    auto const rightThere = traceOf(actual, options, stop);
    // Both read the same stops up to here, so whichever came so far says its number.
    auto const number = leftThere.focusStop() ? leftThere.focusStop() : rightThere.focusStop();
    return std::unexpected { TraceDifference { .stop = number.value_or(leftThere.stops()),
                                               .expected = stateIn(leftThere),
                                               .actual = stateIn(rightThere) } };
}

} // namespace isoline::spectest
