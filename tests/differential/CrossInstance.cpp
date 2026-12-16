// SPDX-License-Identifier: Apache-2.0
#include "CrossInstance.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Comparison.hpp"
#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::differential
{

namespace
{
    /// splitmix64: the pair's choices, the same for the same seed on every host.
    class Choices
    {
      public:
        explicit Choices(uint64_t seed) noexcept: _state { seed } {}

        /// The next value below @p bound (bound > 0).
        [[nodiscard]] uint32_t below(uint32_t bound) noexcept
        {
            return static_cast<uint32_t>(next() % bound);
        }

        /// One of @p options, at the index below() gives.
        template <std::size_t Count>
        [[nodiscard]] std::string_view oneOf(std::array<std::string_view, Count> const& options) noexcept
        {
            return options[below(static_cast<uint32_t>(Count))];
        }

        /// The next 32 bits.
        [[nodiscard]] uint32_t word() noexcept { return static_cast<uint32_t>(next() >> 32U); }

      private:
        [[nodiscard]] uint64_t next() noexcept
        {
            _state += 0x9E37'79B9'7F4A'7C15;
            auto value = _state;
            value = (value ^ (value >> 30U)) * 0xBF58'476D'1CE4'E5B9;
            value = (value ^ (value >> 27U)) * 0x94D0'49BB'1331'11EB;
            return value ^ (value >> 31U);
        }

        uint64_t _state;
    };

    /// What a provider function's body is, from its index i, its successor's name {next}, a constant k and
    /// the provider's function count n. Each reads or writes the provider's own state, so that it computes
    /// another result in the consumer's context; one tail-calls a later provider function; one may trap.
    constexpr auto ProviderBodies = std::to_array<std::string_view>({
        // Its global, written and read.
        "(global.set $g (i32.add (global.get $g) (local.get 0))) (i32.add (global.get $g) (i32.const {k}))",
        // Its memory, written at the argument and read at a fixed word.
        "(i32.store (i32.and (local.get 0) (i32.const 0xffc)) (i32.add (local.get 0) (i32.const {k}))) "
        "(i32.add (i32.load (i32.const {word})) (global.get $g))",
        // A tail call within the provider, its global added first.
        "(return_call {next} (i32.add (local.get 0) (global.get $g)))",
        // A division by the argument's low bits: a trap on 0.
        "(i32.div_u (i32.add (global.get $g) (i32.const {k})) (i32.and (local.get 0) (i32.const 3)))",
    });

    /// What a consumer helper's body is: how it reaches the provider (or a later helper), from an imported
    /// function {import}, an index {slot} of the provider's table (one past its end traps), an index {own}
    /// of the consumer's table that holds an import, and a later helper {later}.
    constexpr auto ConsumerBodies = std::to_array<std::string_view>({
        "(return_call {import} (local.get 0))",
        "(return_call_indirect $theirs (type $u) (local.get 0) (i32.const {slot}))",
        "(return_call_indirect $mine (type $u) (local.get 0) (i32.const {own}))",
        "(return_call_ref $u (local.get 0) (ref.func {import}))",
        "(i32.add (call_ref $u (local.get 0) (ref.func {import})) (global.get $h))",
        "(return_call {later} (i32.add (local.get 0) (i32.load (i32.const 4))))",
    });

    /// How a consumer export calls its helper {helper}, at index {helperSlot} of the consumer's table, before
    /// it reads its own state: the caller's context must be its own again.
    constexpr auto ConsumerCalls = std::to_array<std::string_view>({
        "(call {helper} (local.get 0))",
        "(call_ref $u (local.get 0) (ref.func {helper}))",
        "(call_indirect $mine (type $u) (local.get 0) (i32.const {helperSlot}))",
    });

    /// @p pattern with each `{name}` of @p values replaced.
    [[nodiscard]] std::string filled(std::string_view pattern,
                                     std::span<std::pair<std::string_view, std::string> const> values)
    {
        auto text = std::string { pattern };
        for (auto const& [name, value]: values)
        {
            auto const key = std::format("{{{}}}", name);
            for (auto at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
                text.replace(at, key.size(), value);
        }
        return text;
    }

    /// The validated module of the text @p wat, with every feature; none when it does not compile.
    [[nodiscard]] std::shared_ptr<validate::ValidatedModule const> validatedText(std::string_view wat)
    {
        auto const bytes = text::compileText(wat, text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto module = validate::ValidatedModule::load(*bytes, FeatureSet::all(), binary::DecodeLimits {});
        REQUIRE(module.has_value());
        return std::move(*module);
    }

    /// @p count random bytes, as a data string's escapes.
    [[nodiscard]] std::string dataOf(Choices& choices, uint32_t count)
    {
        auto data = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
            data += std::format("\\{:02x}", choices.below(256));
        return data;
    }

    /// The line of an instance's exported global @p global and memory "mem", each where it exports one.
    [[nodiscard]] std::string stateOf(runtime::Store const& store, uint32_t instance, std::string_view global)
    {
        auto value = std::string { "none" };
        auto memory = std::string { "none" };
        for (auto const& [name, exported]: store.moduleInstance(instance).exports)
        {
            if (exported.kind == binary::ExternKind::Global && name == global)
                value = describe(store.global(exported.address).value());
            if (exported.kind == binary::ExternKind::Memory && name == "mem")
                memory = std::format("{:016x}", memoryDigest(store.memory(exported.address).bytes()));
        }
        return std::format("{} = {}, memory {}", global, value, memory);
    }
} // namespace

InstancePair generateInstancePair(uint64_t seed)
{
    auto choices = Choices { seed };
    auto const providers = 2 + choices.below(3);
    auto const helpers = 3 + choices.below(4);
    auto const providerName = [](uint32_t index) {
        return std::format("$p{}", index);
    };
    auto const importName = [](uint32_t index) {
        return std::format("$ip{}", index);
    };
    auto const helperName = [](uint32_t index) {
        return std::format("$c{}", index);
    };

    // Drawn one by one, in this order: a function's arguments are evaluated in no order C++ fixes.
    auto const providerData = dataOf(choices, 8);
    auto const providerGlobal = choices.word();
    auto provider =
        std::format("(module\n  (type $u (func (param i32) (result i32)))\n  (memory (export \"mem\") 1)\n"
                    "  (data (i32.const 0) \"{}\")\n"
                    "  (global $g (export \"g\") (mut i32) (i32.const {}))\n"
                    "  (table $t (export \"table\") {} funcref)\n  (elem (i32.const 0) func",
                    providerData,
                    providerGlobal,
                    providers);
    for (auto const index: std::views::iota(uint32_t { 0 }, providers))
        provider += " " + providerName(index);
    provider += ")\n";
    for (auto const index: std::views::iota(uint32_t { 0 }, providers))
    {
        // The last one has no later function to tail-call: it reads its global instead.
        auto body = choices.oneOf(ProviderBodies);
        if (body.starts_with("(return_call") && index + 1 == providers)
            body = ProviderBodies[0];
        auto const values = std::to_array<std::pair<std::string_view, std::string>>({
            { "next",
              providerName(index + 1 < providers ? index + 1 + choices.below(providers - index - 1)
                                                 : index) },
            { "k", std::to_string(choices.word()) },
            { "word", std::to_string(4 * choices.below(4)) },
        });
        provider += std::format("  (func {} (export \"p{}\") (type $u)\n    {})\n",
                                providerName(index),
                                index,
                                filled(body, values));
    }
    provider += ")\n";

    // The consumer's table: each helper at its own index, then each import.
    auto consumer = std::string { "(module\n  (type $u (func (param i32) (result i32)))\n" };
    for (auto const index: std::views::iota(uint32_t { 0 }, providers))
        consumer +=
            std::format("  (import \"provider\" \"p{}\" (func {} (type $u)))\n", index, importName(index));
    consumer += std::format("  (import \"provider\" \"table\" (table $theirs {} funcref))\n", providers);
    auto const consumerData = dataOf(choices, 4);
    auto const consumerGlobal = choices.word();
    consumer += std::format("  (memory (export \"mem\") 1)\n  (data (i32.const 0) \"{}\")\n"
                            "  (global $h (export \"h\") (mut i32) (i32.const {}))\n"
                            "  (table $mine {} funcref)\n  (elem (table $mine) (i32.const 0) func",
                            consumerData,
                            consumerGlobal,
                            helpers + providers);
    for (auto const index: std::views::iota(uint32_t { 0 }, helpers))
        consumer += " " + helperName(index);
    for (auto const index: std::views::iota(uint32_t { 0 }, providers))
        consumer += " " + importName(index);
    consumer += ")\n  (elem declare func";
    for (auto const index: std::views::iota(uint32_t { 0 }, helpers))
        consumer += " " + helperName(index);
    for (auto const index: std::views::iota(uint32_t { 0 }, providers))
        consumer += " " + importName(index);
    consumer += ")\n";
    for (auto const index: std::views::iota(uint32_t { 0 }, helpers))
    {
        auto body = choices.oneOf(ConsumerBodies);
        if (body.contains("{later}") && index + 1 == helpers)
            body = ConsumerBodies[0];
        auto const later = index + 1 < helpers ? index + 1 + choices.below(helpers - index - 1) : index;
        auto const values = std::to_array<std::pair<std::string_view, std::string>>({
            { "import", importName(choices.below(providers)) },
            // One past the provider's table is out of bounds: the call traps.
            { "slot", std::to_string(choices.below(providers + 1)) },
            { "own", std::to_string(helpers + choices.below(providers)) },
            { "later", helperName(later) },
        });
        consumer += std::format("  (func {} (type $u)\n    {})\n", helperName(index), filled(body, values));
    }
    for (auto const index: std::views::iota(uint32_t { 0 }, helpers))
    {
        auto const values = std::to_array<std::pair<std::string_view, std::string>>({
            { "helper", helperName(index) },
            { "helperSlot", std::to_string(index) },
        });
        auto const call = filled(choices.oneOf(ConsumerCalls), values);
        consumer += std::format("  (func (export \"e{}\") (type $u)\n"
                                "    (global.set $h (i32.add (global.get $h) (i32.const 1)))\n"
                                "    (i32.store (i32.const 64) (local.get 0))\n"
                                "    (i32.add (i32.add {} (global.get $h)) (i32.load (i32.const 0))))\n",
                                index,
                                call);
    }
    consumer += ")\n";
    return InstancePair { .provider = std::move(provider), .consumer = std::move(consumer) };
}

std::expected<std::vector<std::string>, LoweringRefusal> instancePairCalls(
    Participant const& participant, Lane lane, InstancePair const& pair, std::span<uint32_t const> arguments)
{
    auto const provider = validatedText(pair.provider);
    auto const consumer = validatedText(pair.consumer);
    auto const providerCode = participant.lowerModule(provider, modeOf(lane));
    if (!providerCode)
        return std::unexpected { providerCode.error() };
    auto const consumerCode = participant.lowerModule(consumer, modeOf(lane));
    if (!consumerCode)
        return std::unexpected { consumerCode.error() };
    auto lines = std::vector<std::string> {};
    auto const here = [&] {
        auto executor = participant.makeExecutor(FuzzLimits);
        auto heap = runtime::HeapMemoryAllocator {};
        auto store = runtime::Store { FuzzLimits,
                                      runtime::StoreServices {
                                          .allocator = heap,
                                          .dispatchRows = runtime::testing::dispatchRowsOf(
                                              participant.dispatchRows, FuzzLimits.maxFunctionInstances) } };
        // No assertion here, which may run on a thread of its own: a failure is a line that differs.
        auto const theirs = runtime::instantiate(store, *executor, provider, *providerCode, {});
        if (!theirs)
        {
            lines.push_back("provider: " + describe(theirs.error()));
            return;
        }
        auto imports = std::vector<runtime::ExternValue> {};
        for (auto const& import: consumer->module().imports)
            for (auto const& [name, value]: store.moduleInstance(*theirs).exports)
                if (name == import.name)
                    imports.push_back(value);
        auto const mine = runtime::instantiate(store, *executor, consumer, *consumerCode, imports);
        if (!mine)
        {
            lines.push_back("consumer: " + describe(mine.error()));
            return;
        }
        for (auto const& [name, value]: store.moduleInstance(*mine).exports)
        {
            if (value.kind != binary::ExternKind::Func)
                continue;
            for (auto const argument: arguments)
            {
                auto const args = std::vector<runtime::Value> { runtime::I32 { argument } };
                auto results = std::vector<runtime::Value>(1);
                auto const invoked = runtime::invokeChecked(store, *executor, value.address, args, results);
                auto const outcome = invoked.outcome ? CallOutcome { std::move(results) }
                                                     : CallOutcome { invoked.outcome.error() };
                lines.push_back(std::format("{}({}): {}", name, argument, describe(outcome)));
            }
        }
        lines.push_back("provider " + stateOf(store, *theirs, "g"));
        lines.push_back("consumer " + stateOf(store, *mine, "h"));
    };
    if (!participant.threadStackBytes)
        here();
    else
        REQUIRE(runtime::testing::runOnSmallStack(*participant.threadStackBytes, here).has_value());
    return lines;
}

} // namespace isoline::differential
