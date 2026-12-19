// SPDX-License-Identifier: Apache-2.0
#include "TypedInvocation.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/runtime/RawValue.hpp>

namespace isoline::differential
{

namespace
{

    using binary::ValueType;
    using compiler::TypedEntryRecord;
    using runtime::RawValue;

    /// The integer argument registers past the record's, and the float ones, of a host convention that counts
    /// them apart (hasTypedInvocation()); elsewhere no call is made by them.
#if defined(__x86_64__) && !defined(_WIN32)
    constexpr auto GeneralRegisters = std::size_t { 5 };
    constexpr auto CountsRegistersApart = true;
#elif defined(__aarch64__) || defined(_M_ARM64)
    constexpr auto GeneralRegisters = std::size_t { 7 };
    constexpr auto CountsRegistersApart = true;
#else
    constexpr auto GeneralRegisters = std::size_t { 3 };
    constexpr auto CountsRegistersApart = false;
#endif
    constexpr auto FloatRegisters = std::size_t { 8 };

    /// The stack arguments every call passes, used or not: the caller gives them back, so an entry that takes
    /// fewer does not see the rest. A function of more takes the checked path.
    constexpr auto StackArguments = std::size_t { 64 };

    /// A call's arguments where the host's convention passes them. Every one crosses as a word
    /// (compiler::typedEntryArgumentOf()), so a stack argument is its word whatever its type.
    struct PlacedArguments
    {
        std::array<uint64_t, GeneralRegisters> general {};
        std::array<double, FloatRegisters> floats {};
        std::array<uint64_t, StackArguments> stack {};
    };

    /// Places @p cells, which hold arguments of @p params; none where more than StackArguments are left over.
    [[nodiscard]] std::optional<PlacedArguments> placed(std::span<RawValue const> cells,
                                                        std::span<ValueType const> params)
    {
        auto arguments = PlacedArguments {};
        auto general = std::size_t { 0 };
        auto floats = std::size_t { 0 };
        auto stack = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, params.size()))
        {
            auto const& type = params[index];
            auto const word =
                type == binary::V128 ? std::bit_cast<uint64_t>(&cells[index]) : cells[index].words[0];
            auto const isFloat = type == binary::F32 || type == binary::F64;
            if (isFloat && floats < arguments.floats.size())
                arguments.floats[floats++] = std::bit_cast<double>(word);
            else if (!isFloat && general < arguments.general.size())
                arguments.general[general++] = word;
            else if (stack < arguments.stack.size())
                arguments.stack[stack++] = word;
            else
                return std::nullopt;
        }
        return arguments;
    }

    /// @p Type, for every @p Index.
    template <typename Type, std::size_t /*Index*/>
    using Each = Type;

    /// Calls @p entry with @p record and @p arguments as a C function returning @p Returned.
    template <typename Returned>
    Returned callEntry(void const* entry, TypedEntryRecord const& record, PlacedArguments const& arguments)
    {
        return [&]<std::size_t... Gs, std::size_t... Fs, std::size_t... Ss>(
                   std::index_sequence<Gs...>, std::index_sequence<Fs...>, std::index_sequence<Ss...>) {
            using Entry = Returned (*)(
                TypedEntryRecord const*, Each<uint64_t, Gs>..., Each<double, Fs>..., Each<uint64_t, Ss>...);
            return reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(entry))(
                &record, arguments.general[Gs]..., arguments.floats[Fs]..., arguments.stack[Ss]...);
        }(std::make_index_sequence<GeneralRegisters> {},
               std::make_index_sequence<FloatRegisters> {},
               std::make_index_sequence<StackArguments> {});
    }

    /// Calls @p entry for a function of @p results: its results' cells, in @p record's where they cross
    /// there, and the one a register returns in @p cells' first.
    void enter(void const* entry,
               TypedEntryRecord const& record,
               PlacedArguments const& arguments,
               std::span<ValueType const> results,
               std::span<RawValue> cells)
    {
        if (results.size() != 1 || results.front() == binary::V128)
        {
            callEntry<void>(entry, record, arguments);
            return;
        }
        auto const& type = results.front();
        auto const word = type == binary::F32 || type == binary::F64
                              ? std::bit_cast<uint64_t>(callEntry<double>(entry, record, arguments))
                              : callEntry<uint64_t>(entry, record, arguments);
        // Of a 32-bit number its bits alone are the result, as api::TypedCall reads it.
        auto const isWord = type == binary::I32 || type == binary::F32;
        cells.front().words[0] = isWord ? uint64_t { static_cast<uint32_t>(word) } : word;
    }

} // namespace

bool hasTypedInvocation() noexcept
{
    return CountsRegistersApart;
}

runtime::InvocationResult invokeTyped(runtime::Store& store,
                                      runtime::ICodeExecutor& executor,
                                      runtime::FuncAddr function,
                                      std::span<runtime::Value const> args,
                                      std::span<runtime::Value> results,
                                      std::atomic<uint64_t>& typedCalls) noexcept
{
    auto* const target = hasTypedInvocation() ? executor.typedTarget(store, function) : nullptr;
    if (target == nullptr)
        return runtime::invokeChecked(store, executor, function, args, results);
    auto const& type = store.functionType(function);
    auto argumentCells = std::vector<RawValue> {};
    for (auto const& argument: args)
        argumentCells.push_back(runtime::encodeValue(argument));
    auto const arguments = placed(argumentCells, type.params);
    auto& lane = *target->lane;
    auto const stack = execution::stackPointerNow();
    if (!arguments || !lane.admits(stack))
    {
        auto checked = runtime::invokeChecked(store, executor, function, args, results);
        lane.prepare(stack, *target->code);
        return checked;
    }
    auto resultCells = std::vector<RawValue>(type.results.size());
    auto record = target->record;
    record.results = resultCells.data();
    ++typedCalls;
    lane.begin(stack);
    enter(target->entry, record, *arguments, type.results, resultCells);
    auto invoked = runtime::InvocationResult { .entry = runtime::Entry::Entered,
                                               .outcome = {},
                                               .refusedGrowth = store.growthRecord() };
    if (!lane.end())
        if (auto const ending = lane.abandon(); ending.abrupt)
        {
            invoked.outcome = std::unexpected { *ending.abrupt };
            return invoked;
        }
    for (auto const index: std::views::iota(std::size_t { 0 }, results.size()))
        results[index] = runtime::decodeValue(resultCells[index], type.results[index]);
    return invoked;
}

} // namespace isoline::differential
