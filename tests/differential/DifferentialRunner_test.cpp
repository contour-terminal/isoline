// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "Comparison.hpp"
#include "Corpus.hpp"
#include "CrossInstance.hpp"
#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include "Reach.hpp"
#include "RecordingHost.hpp"
#include "TypedInvocation.hpp"
#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/RelaxedChoices.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/testing/TableTarget.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/TableTarget.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/numerics/CanonicalNan.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/StoredValues.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using namespace isoline;
using namespace isoline::differential;

namespace
{

[[nodiscard]] std::filesystem::path sourceDirectory()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR };
}

/// The binary of a module given as text.
[[nodiscard]] std::vector<std::byte> compiled(std::string_view text)
{
    auto module = text::compileText(text, text::TextLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// What a perturbing participant does after the reference interpreter ran a call: it changes one observable.
using Perturbation = std::function<void(runtime::Store& store,
                                        runtime::ICodeExecutor& inner,
                                        runtime::FuncAddr function,
                                        std::span<runtime::Value> results,
                                        std::expected<void, runtime::Abrupt>& outcome)>;

/// The reference interpreter, its every call perturbed after it ran: a planted divergence.
class PerturbingExecutor final: public runtime::ICodeExecutor
{
  public:
    explicit PerturbingExecutor(Perturbation perturbation): _perturbation { std::move(perturbation) } {}

    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner.engine(); }

    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override
    {
        auto outcome = _inner.invoke(store, function, args, results);
        _perturbation(store, _inner, function, results, outcome);
        return outcome;
    }

  private:
    reference::ReferenceInterpreter _inner;
    Perturbation _perturbation;
};

[[nodiscard]] Participant perturbed(std::string_view name, Perturbation perturbation)
{
    return Participant {
        .name = name,
        .makeExecutor =
            [perturbation = std::move(perturbation)](runtime::StoreLimits const& /*limits*/) {
                return std::make_unique<PerturbingExecutor>(perturbation);
            },
        .lowerModule = referenceParticipant().lowerModule,
    };
}

/// The instance a module function belongs to.
[[nodiscard]] runtime::ModuleInstance const& instanceOf(runtime::Store const& store,
                                                        runtime::FuncAddr function)
{
    return store.moduleInstance(store.function(function).moduleInstance);
}

/// The module every perturbation is planted in: it calls a host import, holds a memory, a table, a mutable
/// global, a global holding a struct, a tag and a passive data and element segment, and has one export that
/// returns, one that throws and one that drops both segments.
constexpr auto PerturbedModule = std::string_view { R"(
(module
  (import "env" "host" (func $host (param i32) (result i32)))
  (memory 1)
  (table 2 funcref)
  (global (mut i32) (i32.const 7))
  (type $box (struct (field (mut i32))))
  (global $object (mut anyref) (struct.new $box (i32.const 7)))
  (tag $tag (param i32))
  (data $passive "isoline")
  (elem $elements func $drop)
  (func (export "run") (param i32) (result i32) (call $host (local.get 0)))
  (func (export "throw") (param i32) (throw $tag (local.get 0)))
  (func $drop (export "drop") (data.drop $passive) (elem.drop $elements))
))" };

/// One perturbation per row of ObservationFields: each changes only its field.
struct PerturbationRow
{
    std::string_view field;
    Perturbation perturbation;
};

[[nodiscard]] std::vector<PerturbationRow> perturbations()
{
    return {
        { .field = "thrown",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& outcome) {
                  // Another exception of the same tag in its place, with another payload.
                  if (outcome || !std::holds_alternative<runtime::Thrown>(outcome.error()))
                      return;
                  auto const thrown = std::get<runtime::Thrown>(outcome.error());
                  auto const tag = store.exception(thrown.exception).tag;
                  auto const replaced = store.addException(tag, { runtime::I32 { 0xBAD } });
                  REQUIRE(replaced.has_value());
                  outcome = std::unexpected { runtime::Abrupt { runtime::Thrown { *replaced } } };
              } },
        { .field = "outcome",
          .perturbation =
              [](runtime::Store& /*store*/,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> results,
                 std::expected<void, runtime::Abrupt>& outcome) {
                  if (outcome && !results.empty())
                      std::get<runtime::I32>(results.front()).bits ^= 1U;
              } },
        { .field = "gcLiveBytes",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // A struct of the box's type no one refers to: garbage the guest never allocated.
                  if (store.function(function).isHost())
                      return;
                  auto const object =
                      std::get<runtime::Ref>(store.global(instanceOf(store, function).globals[1]).value());
                  auto const type = store.objectTypeAt(object.address);
                  REQUIRE(type.has_value());
                  auto fields = std::array<runtime::Value, 1> { runtime::I32 { 1 } };
                  REQUIRE(store.allocateStruct(*type, fields).has_value());
              } },
        { .field = "steps",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // One step more than the reference charged: a FunctionEntry poll of its own.
                  [[maybe_unused]] auto const polled = store.poll(runtime::PollSite::FunctionEntry);
              } },
        { .field = "polls",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // Unwind charges no step: only the observer sees it.
                  [[maybe_unused]] auto const polled = store.poll(runtime::PollSite::Unwind);
              } },
        { .field = "collectionPolls",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // A collection's poll charges no step (D7): only the observer sees it.
                  [[maybe_unused]] auto const polled = store.poll(runtime::PollSite::Collection);
              } },
        { .field = "references",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // The box's field written behind the guest's back: the same object, another graph.
                  if (store.function(function).isHost())
                      return;
                  auto const object =
                      std::get<runtime::Ref>(store.global(instanceOf(store, function).globals[1]).value());
                  auto const type = store.objectTypeAt(object.address);
                  REQUIRE(type.has_value());
                  auto* const field =
                      store.objectAt(object.address) + store.objectLayouts().layoutOf(*type).fieldOffsets[0];
                  runtime::writeStored(field, garbagecollection::StorageKind::I32, runtime::I32 { 0xBAD });
              } },
        { .field = "collections",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& outcome) {
                  // A collection of its own, which the arena never asked for: after a return, whose i32
                  // results hold no reference, as a thrown exception is no root until invokeChecked()
                  // escapes it.
                  if (!outcome)
                      return;
                  [[maybe_unused]] auto const collected =
                      store.collect(garbagecollection::CollectionCause::HostRequest);
              } },
        { .field = "memoryHashes",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  auto const memory = instanceOf(store, function).memories.front();
                  store.memory(memory).bytes().back() ^= std::byte { 1 };
              } },
        { .field = "globals",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  auto& global = store.global(instanceOf(store, function).globals.front());
                  global.assign(runtime::I32 { std::get<runtime::I32>(global.value()).bits + 1 });
              } },
        { .field = "tables",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  auto& table = store.table(instanceOf(store, function).tables.front());
                  table.slots().front() = store.slotOf(runtime::Ref {
                      .kind = runtime::RefKind::Func, .heap = table.element(0).heap, .address = function });
              } },
        { .field = "growth",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // Past the store's limit: refused, and recorded in the call's growth record.
                  [[maybe_unused]] auto const grown =
                      store.growMemory(instanceOf(store, function).memories.front(), uint64_t { 1 } << 20);
              } },
        { .field = "exceptions",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  if (!store.function(function).isHost())
                  {
                      [[maybe_unused]] auto const added = store.addException(
                          instanceOf(store, function).tags.front(), { runtime::I32 { 1 } });
                  }
              } },
        { .field = "segments",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // The passive data segment dropped behind the guest's back, as a lost data.drop would
                  // leave it live.
                  if (!store.function(function).isHost())
                      store.moduleInstance(store.function(function).moduleInstance).data.back().reset();
              } },
        { .field = "chargedStackValues",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  [[maybe_unused]] auto const charged = store.chargeFrame(1);
              } },
        { .field = "staleSlots",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // A row no store gives the slot's word, written over the slot's own as a writer that
                  // skipped Store::slotOf() would leave it: what call_indirect would jump through.
                  static auto const forged = runtime::FunctionDispatch {};
                  auto const row =
                      std::bit_cast<std::array<std::byte, sizeof(runtime::FunctionDispatch const*)>>(&forged);
                  auto const bytes = std::as_writable_bytes(
                      store.table(instanceOf(store, function).tables.front()).slots().first(1));
                  std::ranges::copy(row, bytes.subspan(runtime::RefSlot::layout().rowOffset).begin());
              } },
        { .field = "hostTrace",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& inner,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // The imported host function, called once more past the executor: no poll, no step.
                  auto const host = instanceOf(store, function).functions.front();
                  auto context = runtime::HostContext { store, inner, std::nullopt };
                  auto const args = std::vector<runtime::Value> { runtime::I32 { 99 } };
                  auto results = std::vector<runtime::Value>(1);
                  [[maybe_unused]] auto const called =
                      store.function(host).host->call(context, args, results);
              } },
    };
}

/// FuzzLimits with a tenth of its steps: what the edge modules run with in the unit run, where a sanitizer
/// makes each step slow. The call depth (1'000 frames) is still reached well within it.
constexpr auto EdgeLimits = [] {
    auto limits = FuzzLimits;
    limits.maxSteps = 10'000;
    return limits;
}();

/// Every committed spec binary: what agreesOnTheSpecSelftests runs.
[[nodiscard]] std::vector<std::filesystem::path> specBinaries()
{
    auto binaries = std::vector<std::filesystem::path> {};
    for (auto const& entry:
         std::filesystem::recursive_directory_iterator { sourceDirectory() / "tests" / "spec" })
    {
        if (entry.is_regular_file() && entry.path().extension() == ".wasm")
            binaries.push_back(entry.path());
    }
    std::ranges::sort(binaries);
    return binaries;
}

/// A spec binary that costs more to compare than most, and what one lane of it costs: the spec-interpreters,
/// spec-compiled and spec-guard shards on it together, in milliseconds under x86-64 AddressSanitizer (their
/// shares are alike, and so is spec-arm64's, which runs every engine at once). A part of the
/// suite is balanced by these costs (partOf()), so that the few binaries that cost most do not pile into
/// one part. Re-measured as the suite or the engines change: a row off by some, or a binary that has come to
/// cost more and has no row, only unbalances the parts, never drops a binary from them.
struct SpecCost
{
    std::string_view module; ///< Its path under tests/spec.
    uint64_t milliseconds;   ///< What one lane of it costs.
};

/// Every spec binary that costs more than DefaultSpecCost, costliest first.
constexpr auto SpecCosts = std::to_array<SpecCost>({
    { .module = "wasm3/core/call_indirect/call_indirect.0.wasm", .milliseconds = 358'162 },
    { .module = "wasm3/core/call/call.0.wasm", .milliseconds = 349'562 },
    { .module = "wasm3/core/return_call_ref/return_call_ref.0.wasm", .milliseconds = 66'593 },
    { .module = "wasm3/core/stack/stack.0.wasm", .milliseconds = 66'004 },
    { .module = "wasm3/core/multi-memory/memory_grow/memory_grow.43.wasm", .milliseconds = 52'499 },
    { .module = "wasm3/core/return_call_indirect/return_call_indirect.0.wasm", .milliseconds = 40'198 },
    { .module = "wasm3/core/memory64/memory_grow64/memory_grow64.37.wasm", .milliseconds = 36'084 },
    { .module = "wasm3/core/fac/fac.0.wasm", .milliseconds = 35'564 },
    { .module = "wasm3/core/float_exprs/float_exprs.921.wasm", .milliseconds = 35'472 },
    { .module = "wasm3/core/nop/nop.0.wasm", .milliseconds = 29'793 },
    { .module = "wasm3/core/return_call/return_call.0.wasm", .milliseconds = 29'740 },
    { .module = "wasm3/core/loop/loop.0.wasm", .milliseconds = 28'906 },
    { .module = "wasm3/core/local_tee/local_tee.0.wasm", .milliseconds = 24'012 },
    { .module = "wasm3/core/float_exprs/float_exprs.821.wasm", .milliseconds = 23'020 },
    { .module = "wasm3/core/memory_size/memory_size.0.wasm", .milliseconds = 14'684 },
    { .module = "wasm3/core/global/global.0.wasm", .milliseconds = 13'128 },
    { .module = "wasm3/core/multi-memory/memory_trap0/memory_trap0.0.wasm", .milliseconds = 6'876 },
    { .module = "wasm3/core/names/names.4.wasm", .milliseconds = 6'088 },
    { .module = "wasm3/core/labels/labels.0.wasm", .milliseconds = 5'457 },
    { .module = "wasm3/core/multi-memory/float_exprs1/float_exprs1.0.wasm", .milliseconds = 4'934 },
    { .module = "wasm3/core/left-to-right/left-to-right.0.wasm", .milliseconds = 4'672 },
    { .module = "wasm3/core/skip-stack-guard-page/skip-stack-guard-page.0.wasm", .milliseconds = 4'517 },
    { .module = "wasm3/core/block/block.0.wasm", .milliseconds = 4'420 },
    { .module = "wasm3/core/if/if.0.wasm", .milliseconds = 3'798 },
    { .module = "wasm3/core/select/select.0.wasm", .milliseconds = 3'692 },
    { .module = "wasm3/core/br/br.0.wasm", .milliseconds = 3'305 },
    { .module = "wasm3/core/br_if/br_if.0.wasm", .milliseconds = 3'161 },
    { .module = "wasm3/core/memory_grow/memory_grow.51.wasm", .milliseconds = 2'886 },
    { .module = "wasm3/core/multi-memory/memory_grow/memory_grow.2.wasm", .milliseconds = 2'566 },
    { .module = "wasm3/core/memory64/memory_trap64/memory_trap64.0.wasm", .milliseconds = 2'516 },
    { .module = "wasm3/core/unreachable/unreachable.0.wasm", .milliseconds = 2'456 },
    { .module = "wasm3/core/address/address.93.wasm", .milliseconds = 2'221 },
    { .module = "wasm3/core/memory64/load64/load64.0.wasm", .milliseconds = 2'006 },
});

/// What one lane of every spec binary SpecCosts does not name costs: their mean, invalid and malformed ones
/// (which cost almost nothing) included.
constexpr auto DefaultSpecCost = uint64_t { 33 };

/// The path under tests/spec of the spec binary at @p binary, as SpecCosts spells it.
/// @param binary The binary, as specBinaries() lists it.
/// @return Its path under tests/spec, with forward slashes.
[[nodiscard]] std::string specModuleOf(std::filesystem::path const& binary)
{
    return binary.lexically_relative(sourceDirectory() / "tests" / "spec").generic_string();
}

/// What one lane of comparing the spec binary at @p binary costs (SpecCosts).
/// @param binary The binary, as specBinaries() lists it.
/// @return Its cost, in SpecCost::milliseconds.
[[nodiscard]] uint64_t costOf(std::filesystem::path const& binary)
{
    auto const module = specModuleOf(binary);
    auto const row = std::ranges::find(SpecCosts, std::string_view { module }, &SpecCost::module);
    return row == SpecCosts.end() ? DefaultSpecCost : row->milliseconds;
}

/// The key that spreads the items of like cost over the suite: @p index with its @p width low bits reversed.
/// Taken in its order, every stretch of the items, the last ones the parts take included, is a sample of
/// the whole suite rather than one stretch of it.
/// @param index The item's index in the suite's order.
/// @param width How many bits an index of the suite takes.
/// @return The key.
[[nodiscard]] constexpr std::size_t spreadKeyOf(std::size_t index, int width)
{
    auto key = std::size_t { 0 };
    for (auto const bit: std::views::iota(0, width))
        key = (key << 1U) | ((index >> static_cast<unsigned>(bit)) & 1U);
    return key;
}

/// One part of @p items, which the parts split by cost: costliest first, and of like cost spread over the
/// suite (spreadKeyOf()), each item goes to the part that costs least so far (the lowest part of those that
/// tie), so that every part costs about as much as the others, and no part holds more than its share and one
/// item. The parts a costliest item fills first take only the last items of the default cost, which the
/// spread makes a sample of the whole suite (Differential.specPartsSampleTheWholeSuite):
/// compiledAgreesOnTheSpecSelftests judges each part by what it compiles. Every item is in exactly one part,
/// whatever the count of parts.
/// The one split of the suite: specRunsOfThisPart() takes its part through it, and
/// Differential.specPartsTakeEveryBinaryOnce checks it.
/// @param items Every item, in the suite's order (paths, or what is known of each).
/// @param part The part.
/// @param parts How many parts the items are split into.
/// @param costOf What an item costs.
/// @return The part's items, in their order.
template <typename Item, typename Cost>
[[nodiscard]] std::vector<Item> partOf(std::span<Item const> items,
                                       uint64_t part,
                                       uint64_t parts,
                                       Cost costOf)
{
    auto costs = std::vector<uint64_t> {};
    costs.reserve(items.size());
    for (auto const& item: items)
        costs.push_back(costOf(item));
    auto order = std::vector<std::size_t> {};
    order.reserve(items.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, items.size()))
        order.push_back(index);
    auto const width = std::bit_width(items.size());
    // The costliest first; of like cost, the lowest key first.
    std::ranges::sort(order, std::ranges::greater {}, [&](std::size_t index) {
        return std::tuple { costs[index], ~spreadKeyOf(index, width) };
    });
    auto loads = std::vector<uint64_t>(parts, 0);
    auto owners = std::vector<uint64_t>(items.size(), 0);
    for (auto const index: order)
    {
        auto const lightest = std::ranges::min_element(loads);
        *lightest += costs[index];
        owners[index] = static_cast<uint64_t>(std::distance(loads.begin(), lightest));
    }
    auto taken = std::vector<Item> {};
    for (auto const [index, item]: core::views::enumerate(items))
    {
        if (owners[static_cast<std::size_t>(index)] == part)
            taken.push_back(item);
    }
    return taken;
}

/// Whether the harness compares a spec binary (loadForComparison()).
enum class SpecComparison : uint8_t
{
    NotCompared, ///< Malformed, invalid, or an import the harness does not provide.
    Compared,    ///< Loaded and compared.
};

/// One spec binary a ctest entry runs.
struct SpecBinary
{
    std::filesystem::path path;                              ///< Where it is.
    std::vector<std::byte> bytes;                            ///< What it holds.
    SpecComparison comparison = SpecComparison::NotCompared; ///< Whether it is compared.
    /// Its seed: how many binaries of the suite up to it, itself included, are compared. Counted over the
    /// whole suite, so that a binary meets the same seed however the suite is split.
    uint64_t seed = 0;
};

/// Which part of a split this ctest entry runs (partOf()): ISOLINE_DIFFERENTIAL_SPEC_PART of
/// ISOLINE_DIFFERENTIAL_SPEC_PARTS, which CMake sets per entry (isolineDifferentialShards' part counts), the
/// whole when unset; of the part, the ISOLINE_DIFFERENTIAL_SPEC_SAMPLE-th.
struct EntryPart
{
    uint64_t part = 0;    ///< The part.
    uint64_t parts = 1;   ///< How many parts there are.
    ReplayScope scope {}; ///< Which of the part's items are taken.
};

/// This ctest entry's EntryPart.
[[nodiscard]] EntryPart thisEntrysPart()
{
    auto const entry = EntryPart {
        .part = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SPEC_PART", 0),
        .parts = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SPEC_PARTS", 1),
        .scope = ReplayScope { .sample = isoline::execution::testing::numberFromEnvironment(
                                   "ISOLINE_DIFFERENTIAL_SPEC_SAMPLE", 1) },
    };
    REQUIRE(entry.part < entry.parts);
    return entry;
}

/// @p entry's part of @p items (partOf()), and of the part every sample-th.
/// @param items Every item of the split, in the suite's order.
/// @param entry The part this ctest entry runs.
/// @param costOf What an item costs.
/// @return The items taken, in their order.
template <typename Item, typename Cost>
[[nodiscard]] std::vector<Item> sampledPartOf(std::span<Item const> items,
                                              EntryPart const& entry,
                                              Cost costOf)
{
    auto taken = std::vector<Item> {};
    for (auto&& [index, item]: core::views::enumerate(partOf(items, entry.part, entry.parts, costOf)))
        if (isSampled(static_cast<uint64_t>(index), entry.scope))
            taken.push_back(std::move(item));
    return taken;
}

/// Every binary of the spec suite, loaded, each with its seed: the other parts' too, for the count of
/// compared ones before each (SpecBinary::seed).
[[nodiscard]] std::vector<SpecBinary> loadedSpecBinaries()
{
    auto const binaries = specBinaries();
    REQUIRE(binaries.size() > 1'000);
    auto all = std::vector<SpecBinary> {};
    auto compared = uint64_t { 0 };
    for (auto const& path: binaries)
    {
        auto bytes = readModule(path);
        REQUIRE(bytes.has_value());
        auto const comparison =
            loadForComparison(*bytes) ? SpecComparison::Compared : SpecComparison::NotCompared;
        if (comparison == SpecComparison::Compared)
            ++compared;
        all.push_back(SpecBinary {
            .path = path, .bytes = std::move(*bytes), .comparison = comparison, .seed = compared });
    }
    return all;
}

/// One run of the spec suite: a binary in one lane. The suite is split by run, not by binary, so that a
/// binary's two lanes may land in two parts: the costliest binaries (call.0 and call_indirect.0, about a
/// fifth of the suite each) would take a part past its budget on their own. The runs are lane by lane, so
/// that the runs of like cost, which partOf() deals out in turn, give every part both lanes alike.
struct SpecRun
{
    SpecBinary const* binary = nullptr; ///< The binary.
    Lane lane = Lane::Deterministic;    ///< The lane it runs in.
};

/// This ctest entry's part of the spec suite's runs (thisEntrysPart()).
struct SpecPart
{
    std::vector<SpecRun> runs; ///< The part's runs, in the suite's order.
    std::size_t suiteRuns = 0; ///< How many runs the whole suite has.
};

/// This ctest entry's SpecPart of @p binaries.
/// @param binaries Every binary of the suite (loadedSpecBinaries()), which the runs point into.
[[nodiscard]] SpecPart specRunsOfThisPart(std::span<SpecBinary const> binaries)
{
    auto runs = std::vector<SpecRun> {};
    for (auto const lane: EveryLane)
        for (auto const& binary: binaries)
            runs.push_back(SpecRun { .binary = &binary, .lane = lane });
    return SpecPart { .runs = sampledPartOf(std::span<SpecRun const> { runs },
                                            thisEntrysPart(),
                                            [](SpecRun const& run) { return costOf(run.binary->path); }),
                      .suiteRuns = runs.size() };
}

/// How a spec binary is compared, lane by lane: its arguments, and the lanes it is left out of.
struct SpecLanes
{
    ArgumentFloats productionFloats = ArgumentFloats::Any; ///< Lane 2's float arguments; lane 1's are any.
    bool (*isExcluded)(std::string const& what, Lane lane) = nullptr; ///< Whether a lane leaves it out.
};

/// A spec module a lane leaves out, and why: lane 2 tolerates an operation's NaN as the CPU made it only in a
/// NaN-valued result, global or memory word (LaneRules), so a module whose own constants or operations make a
/// NaN that reaches what no such rule excuses (an integer reinterpretation of it, a comparison of its bits,
/// the x86 default NaN in place of the reference's canonical one) would be red whatever its arguments.
/// NaN-free arguments (ArgumentFloats::NanFree) keep every other module's lane 2 green whatever its seed;
/// they cannot keep a module's own operations from making a NaN out of non-NaN operands (0/0, inf/inf).
struct SpecExclusion
{
    std::string_view module; ///< Its path under tests/spec.
    Lane lane;               ///< The lane that leaves it out.
    std::string_view reason; ///< What NaN of its own reaches what.
};

/// Every spec module a lane leaves out. Lane 1 (Deterministic) is exact on every module: no row names it.
constexpr auto SpecExclusions = std::to_array<SpecExclusion>({
    { .module = "wasm3/core/float_exprs/float_exprs.385.wasm",
      .lane = Lane::Production,
      .reason = "the f32 loop-invariant divisor test's init stores its floats at any address, so the bytes "
                "of two make a NaN the loop then divides, and check loads its words at any address: a "
                "quotient NaN's payload, which lane 2 leaves as the CPU made it, is read across a word "
                "boundary as a number" },
    { .module = "wasm3/core/float_exprs/float_exprs.399.wasm",
      .lane = Lane::Production,
      .reason = "the f64 loop-invariant divisor test's init stores its floats at any address, so the bytes "
                "of two make a NaN the loop then divides, and check loads its words at any address: a "
                "quotient NaN's payload, which lane 2 leaves as the CPU made it, is read across a word "
                "boundary as a number" },
    { .module = "wasm3/core/float_exprs/float_exprs.856.wasm",
      .lane = Lane::Production,
      .reason =
          "f32/f64.canonical_nan_bitpattern divide floats it reinterprets from its integer arguments, and "
          "reinterpret the quotient back: a NaN's payload, which lane 2 leaves as the CPU made it, is an "
          "integer result" },
    { .module = "wasm3/core/float_exprs/float_exprs.385.wasm",
      .lane = Lane::Production,
      .reason = "run divides the f32 words of its memory by its argument, which makes 0/0 a NaN from the "
                "zeros of a fresh memory and a zero argument: x86-64's default NaN (0xffc00000) in place of "
                "the reference's canonical one (0x7fc00000). The memory's NaN word is tolerated, but check "
                "loads an f32 at any address, and one straddling that word reads its sign bit as a bit of a "
                "number (#261)" },
});

static_assert(std::ranges::none_of(SpecExclusions,
                                   [](SpecExclusion const& row) { return row.lane == Lane::Deterministic; }),
              "lane 1 is exact on every spec module: no exclusion names it");

/// Whether @p lane leaves out the spec binary at @p path (SpecExclusions), compared in its generic form: the
/// rows name their modules with forward slashes, which a Windows path spells with backslashes.
[[nodiscard]] bool isExcludedSpecModule(std::string const& path, Lane lane)
{
    auto const generic = std::filesystem::path { path }.generic_string();
    return std::ranges::any_of(SpecExclusions, [&](SpecExclusion const& row) {
        return row.lane == lane && generic.ends_with(row.module);
    });
}

/// How a spec selftest compares a binary: NaN-free arguments in lane 2, the exclusions left out.
constexpr auto SpecSelftestLanes =
    SpecLanes { .productionFloats = ArgumentFloats::NanFree, .isExcluded = &isExcludedSpecModule };

/// Which engines a case compares with the reference.
enum class Engines : uint8_t
{
    Every,        ///< everyEngine(): the interpreters and, where the host runs it, the compiled engine.
    Interpreters, ///< The reference and the fast interpreter's dispatches.
    Compiled,     ///< The reference and the compiled engine in the lane's mode.
    /// The reference, the compiled engine in the lane's mode checking explicitly, and on guard pages on each
    /// published layout: guard-page code against both.
    CompiledGuard,
};

/// The participants of @p engines in @p lane, the reference computing @p relaxed's choices.
[[nodiscard]] std::vector<Participant> participantsOf(
    Engines engines,
    Lane lane,
    numerics::RelaxedChoicePolicy const& relaxed = numerics::RelaxedChoicePolicy::deterministic())
{
    auto participants = std::vector<Participant> { referenceParticipant(relaxed) };
    switch (engines)
    {
        case Engines::Every: return everyEngine(lane);
        case Engines::Interpreters:
            for (auto const dispatch: interpreter::availableDispatches())
                participants.push_back(interpreterParticipant(dispatch));
            break;
        case Engines::Compiled:
            participants.push_back(
                compiledParticipant(modeOf(lane), execution::HostCpuFeatureProbe {}.features()));
            break;
        case Engines::CompiledGuard: {
            auto const features = execution::HostCpuFeatureProbe {}.features();
            participants.push_back(compiledParticipant(modeOf(lane), features));
            for (auto const& layout: runtime::MemoryLayoutTable)
                participants.push_back(compiledGuardParticipant(modeOf(lane), features, layout.row));
            break;
        }
    }
    return participants;
}

/// Fails naming @p outcome's divergence, when it is one.
void requireNoFinding(std::expected<Verdict, Divergence> const& outcome, std::string const& what)
{
    if (!outcome)
        FAIL(std::format("{}: {} diverges in {}: expected {}, got {}",
                         what,
                         outcome.error().participant,
                         outcome.error().field,
                         outcome.error().expected,
                         outcome.error().actual));
}

/// Runs @p module on @p engines in @p lane, and fails naming the divergence.
/// @param lanes For a spec binary: lane 2's float arguments, and the lanes the exclusion table leaves it out
///              of (whose verdict is reported Agree).
/// @return The lane's verdict.
Verdict requireLaneAgreement(std::span<std::byte const> module,
                             std::span<std::byte const> seed,
                             InterruptionPlan plan,
                             std::string const& what,
                             Lane lane,
                             runtime::StoreLimits const& limits = FuzzLimits,
                             Engines engines = Engines::Every,
                             SpecLanes lanes = {})
{
    if (lanes.isExcluded != nullptr && lanes.isExcluded(what, lane))
        return Verdict::Agree;
    auto const floats = lane == Lane::Production ? lanes.productionFloats : ArgumentFloats::Any;
    // Lane 2 compares compiled code against the reference at the compiled engine's relaxed choices (P5b
    // Decision D14), and the interpreters, which compute the deterministic profile in both modes, against it
    // at that profile: two runs where the two differ (arm64's fused madd).
    auto const policy = compiledRelaxedPolicy();
    if (lane == Lane::Production && hasCompiledEngine() && engines != Engines::Interpreters
        && !(policy == numerics::RelaxedChoicePolicy::deterministic()))
    {
        if (engines == Engines::Every)
        {
            auto const interpreted =
                DifferentialRunner {
                    participantsOf(Engines::Interpreters, lane), lane, limits, plan, EveryRunObserved, floats
                }
                    .run(module, seed);
            requireNoFinding(interpreted, what);
        }
        auto const compiled =
            DifferentialRunner { participantsOf(
                                     engines == Engines::Every ? Engines::Compiled : engines, lane, policy),
                                 lane,
                                 limits,
                                 plan,
                                 EveryRunObserved,
                                 floats }
                .run(module, seed);
        requireNoFinding(compiled, what);
        return verdictOf(compiled);
    }
    auto const runner =
        DifferentialRunner { participantsOf(engines, lane), lane, limits, plan, EveryRunObserved, floats };
    auto const outcome = runner.run(module, seed);
    requireNoFinding(outcome, what);
    return verdictOf(outcome);
}

/// Runs @p module on @p engines in both lanes, and fails naming the divergence.
/// @return The verdict of each lane, in Lane order.
std::array<Verdict, 2> requireAgreement(std::span<std::byte const> module,
                                        std::span<std::byte const> seed,
                                        InterruptionPlan plan,
                                        std::string const& what,
                                        runtime::StoreLimits const& limits = FuzzLimits,
                                        Engines engines = Engines::Every)
{
    auto verdicts = std::array<Verdict, 2> {};
    for (auto const lane: EveryLane)
        verdicts[std::to_underlying(lane)] =
            requireLaneAgreement(module, seed, plan, what, lane, limits, engines);
    return verdicts;
}

/// Runs every compared spec binary of this entry's part (specRunsOfThisPart()) on @p engines (Compiled or
/// CompiledGuard) in its lane, each binary with its own seed, and checks what
/// compiledAgreesOnTheSpecSelftests pins: lane 1 exact, and most binaries compiled.
/// @param engines The compiled participants.
void requireCompiledAgreementOnTheSpecSelftests(Engines engines)
{
    auto compared = std::array<std::size_t, 2> {};
    auto verdicts = std::array<std::array<std::size_t, std::to_underlying(Verdict::Finding) + 1>, 2> {};
    auto const count = [&](Lane lane, Verdict verdict) {
        return verdicts[std::to_underlying(lane)][std::to_underlying(verdict)];
    };
    auto const binaries = loadedSpecBinaries();
    for (auto const& [binary, lane]: specRunsOfThisPart(binaries).runs)
    {
        if (binary->comparison == SpecComparison::NotCompared)
            continue;
        ++compared[std::to_underlying(lane)];
        auto const seed = seedBytes(binary->seed);
        auto const verdict = requireLaneAgreement(binary->bytes,
                                                  seed,
                                                  interruptionFor(seed),
                                                  binary->path.string(),
                                                  lane,
                                                  FuzzLimits,
                                                  engines,
                                                  SpecSelftestLanes);
        ++verdicts[std::to_underlying(lane)][std::to_underlying(verdict)];
    }
    for (auto const lane: EveryLane)
        UNSCOPED_INFO(nameOf(lane) << ": " << count(lane, Verdict::Agree) << " agree, "
                                   << count(lane, Verdict::NanPayload) << " NaN payloads, "
                                   << count(lane, Verdict::Inconclusive) << " inconclusive");
    // Lane 1 is exact: no NaN payload is tolerated there. Most binaries the compiler compiles; the rest use a
    // deferred feature (SIMD, exceptions), which is a binary's own, whatever its lane: the part's runs of
    // both lanes are judged together. A part a costliest binary fills first holds a handful of runs of a
    // lane, or none, too few to judge a lane on alone (part 0 of 8: six of lane 2, of which three SIMD
    // binaries).
    CHECK(count(Lane::Deterministic, Verdict::NanPayload) == 0);
    auto ran = std::size_t { 0 };
    for (auto const lane: EveryLane)
        ran += count(lane, Verdict::Agree) + count(lane, Verdict::NanPayload);
    auto const comparedRuns = std::ranges::fold_left(compared, std::size_t { 0 }, std::plus {});
    CHECK((comparedRuns == 0 || ran * 2 > comparedRuns));
}

} // namespace

TEST_CASE("Differential.agreesOnTheSpecSelftests")
{
    // R15: the corpus is every binary of the committed spec suite, whatever its fixture format, split into
    // the ctest entries' parts (specRunsOfThisPart()); a build whose ISOLINE_DIFFERENTIAL_SPEC_SAMPLE is
    // above 1 (ThreadSanitizer's) compares every sample-th of a part. The interpreters here;
    // compiledAgreesOnTheSpecSelftests the compiled engine.
    auto const binaries = loadedSpecBinaries();
    auto const part = specRunsOfThisPart(binaries);
    auto compared = std::size_t { 0 };
    for (auto const& [binary, lane]: part.runs)
    {
        if (binary->comparison == SpecComparison::Compared)
            ++compared;
        auto const seed = seedBytes(binary->seed);
        requireLaneAgreement(binary->bytes,
                             seed,
                             interruptionFor(seed),
                             binary->path.string(),
                             lane,
                             FuzzLimits,
                             Engines::Interpreters,
                             SpecSelftestLanes);
    }
    // Most are invalid or malformed on purpose; the valid ones are compared: over a thousand binaries of the
    // suite, extrapolated from this part's share of its runs.
    CHECK(compared * part.suiteRuns > 1'000 * EveryLane.size() * part.runs.size());
}

TEST_CASE("Differential.specExclusionsMatchThePlatformsPaths")
{
    // Every exclusion row matches its module as the platform spells the path (backslashes on Windows), and
    // only in the lane it names.
    for (auto const& row: SpecExclusions)
    {
        auto const native =
            (std::filesystem::path { "tests" } / "spec" / std::filesystem::path { row.module })
                .make_preferred()
                .string();
        INFO(native);
        CHECK(isExcludedSpecModule(native, row.lane));
        CHECK_FALSE(isExcludedSpecModule(
            native, row.lane == Lane::Production ? Lane::Deterministic : Lane::Production));
    }
}

TEST_CASE("Differential.floatExprs385DividesExactlyWhereLane2LeavesItOut")
{
    // float_exprs.385 at the seed lane 2 went red on in x86-64 compiled code (#261): its memories differed
    // only in the sign of the NaN 0/0 made, which a later unaligned check read as a number (SpecExclusions).
    // The divisions themselves are exact: lane 1, which canonicalizes every NaN, agrees at that seed on every
    // engine, compiled code included, as no reciprocal multiply or rounding mode other than the default
    // would.
    auto const path =
        sourceDirectory() / "tests" / "spec" / "wasm3" / "core" / "float_exprs" / "float_exprs.385.wasm";
    CHECK(isExcludedSpecModule(path.string(), Lane::Production));
    auto const module = readModule(path);
    REQUIRE(module.has_value());
    REQUIRE(loadForComparison(*module).has_value());
    constexpr auto RedSeed = uint64_t { 908 };
    auto const seed = seedBytes(RedSeed);
    CHECK(requireLaneAgreement(*module, seed, interruptionFor(seed), path.string(), Lane::Deterministic)
          == Verdict::Agree);
}

TEST_CASE("Differential.specPartsTakeEveryBinaryOnce")
{
    // However many ctest entries the spec selftests are split into, each binary is in exactly one of them.
    auto const binaries = specBinaries();
    for (auto const parts:
         { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 }, uint64_t { 4 }, uint64_t { 7 }, uint64_t { 8 } })
    {
        auto taken = std::vector<std::filesystem::path> {};
        for (auto const part: std::views::iota(uint64_t { 0 }, parts))
        {
            auto const ofPart =
                partOf(std::span<std::filesystem::path const> { binaries }, part, parts, costOf);
            taken.insert(taken.end(), ofPart.begin(), ofPart.end());
        }
        std::ranges::sort(taken);
        CHECK(taken == binaries);
    }
}

TEST_CASE("Differential.specPartsBalanceTheirCost")
{
    // Every SpecCosts row names a binary of the suite, costlier than the default, the costliest first; and
    // split into as many parts as tests/differential/CMakeLists.txt splits a spec shard into, the runs (a
    // binary in a lane) cost alike per part: none more than a tenth above the mean.
    auto const binaries = specBinaries();
    for (auto const& row: SpecCosts)
    {
        INFO(row.module);
        CHECK(std::ranges::any_of(binaries, [&](std::filesystem::path const& binary) {
            return specModuleOf(binary) == row.module;
        }));
        CHECK(row.milliseconds > DefaultSpecCost);
    }
    CHECK(std::ranges::is_sorted(SpecCosts, std::ranges::greater {}, &SpecCost::milliseconds));
    auto runs = std::vector<std::filesystem::path> {};
    for (auto const& binary: binaries)
        runs.insert(runs.end(), EveryLane.size(), binary);
    auto const costOfAll = [](std::span<std::filesystem::path const> paths) {
        auto cost = uint64_t { 0 };
        for (auto const& path: paths)
            cost += costOf(path);
        return cost;
    };
    auto const total = costOfAll(runs);
    for (auto const parts: { uint64_t { 4 }, uint64_t { 6 }, uint64_t { 8 } })
        for (auto const part: std::views::iota(uint64_t { 0 }, parts))
        {
            INFO(part << " of " << parts);
            CHECK(costOfAll(partOf(std::span<std::filesystem::path const> { runs }, part, parts, costOf))
                      * parts * 10
                  <= total * 11);
        }
}

TEST_CASE("Differential.specPartsSampleTheWholeSuite")
{
    // compiledAgreesOnTheSpecSelftests judges each part by what it compiles, so a part's binaries of the
    // default cost are a sample of the whole suite, not one stretch of it: the parts a costliest binary fills
    // first, which take only the last of them, take them from its first quarter and its last alike. The runs
    // are lane by lane, as specRunsOfThisPart() makes them.
    auto const binaries = specBinaries();
    auto runs = std::vector<std::filesystem::path> {};
    for ([[maybe_unused]] auto const lane: EveryLane)
        runs.insert(runs.end(), binaries.begin(), binaries.end());
    auto indices = std::vector<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, runs.size()))
        indices.push_back(index);
    auto const costOfRun = [&](std::size_t index) {
        return costOf(runs[index]);
    };
    for (auto const parts: { uint64_t { 4 }, uint64_t { 6 }, uint64_t { 8 } })
        for (auto const part: std::views::iota(uint64_t { 0 }, parts))
        {
            INFO(part << " of " << parts);
            auto cheap = partOf(std::span<std::size_t const> { indices }, part, parts, costOfRun);
            std::erase_if(cheap, [&](std::size_t index) { return costOfRun(index) != DefaultSpecCost; });
            REQUIRE(!cheap.empty());
            CHECK(cheap.front() * 4 < runs.size());
            CHECK(cheap.back() * 4 >= runs.size() * 3);
        }
}

TEST_CASE("Differential.compiledAgreesOnTheSpecSelftests")
{
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    // The same binaries and seeds on the reference and the compiled engine, in both lanes: lane 2 compiles
    // Production, which leaves an operation's NaN as the CPU made it, so a NaN-valued result or global may
    // differ (NanPayload) and nothing else may.
    requireCompiledAgreementOnTheSpecSelftests(Engines::Compiled);
}

TEST_CASE("Differential.guardAgreesOnTheSpecSelftests", "[guardpages]")
{
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    isoline::execution::testing::requireGuardPageCode();
    // As compiledAgreesOnTheSpecSelftests, with the compiled engine on guard pages on both published layouts
    // beside the explicit one (spec §7): every out-of-bounds access of the suite traps through a fault, or
    // through the explicit check the layout leaves, as the reference's explicit check does, with its steps
    // and memory, in both lanes.
    requireCompiledAgreementOnTheSpecSelftests(Engines::CompiledGuard);
}

TEST_CASE("Differential.compiledAgreesOnTheSpecSelftestsOnArm64")
{
    // On an arm64 host whose float row pins FPCR, the compiled engine is a participant (P6 Task 13 offers its
    // row): a backend withheld again fails here rather than skipping the compiled lanes. The binaries run on
    // three participants at once, the reference, the fast interpreter and arm64's compiled code, in both
    // lanes, natively and under qemu.
    if (HostArchitecture != compiler::machine::Architecture::Arm64
        || HostFloatEnvironmentPinning != runtime::FloatEnvironmentPinning::Pinned)
        SKIP("not an arm64 host whose float row pins the control register");
    REQUIRE(hasCompiledEngine());
    for (auto const lane: EveryLane)
        REQUIRE(std::ranges::any_of(everyEngine(lane), [](Participant const& participant) {
            return participant.name.starts_with("compiled.");
        }));
    requireCompiledAgreementOnTheSpecSelftests(Engines::Every);
}

namespace
{

/// One run of Differential.specLane2HoldsWhateverTheSeed: a compared spec binary at one shifted seed.
struct ShiftedSeed
{
    SpecBinary const* binary = nullptr; ///< The binary.
    uint64_t shift = 0;                 ///< How far its seed is shifted.
};

} // namespace

TEST_CASE("Differential.specLane2HoldsWhateverTheSeed")
{
    // A binary added to the suite shifts every later binary's seed by one (SpecBinary::seed): lane 2's green
    // must not rest on a seed's luck. Every compared binary, on every engine in lane 2, with its seed shifted
    // by one to SeedShifts: none diverges but those SpecExclusions leaves out, which are left out whatever
    // the seed. The ctest entries split the (binary, shift) runs, not the binaries: a binary's shifts cost
    // alike, and the costliest binaries (call.0, call_indirect.0: about 100 s a shift under AddressSanitizer)
    // would take a part past its budget on their own; their shifts land in parts of their own instead.
    constexpr auto SeedShifts = uint64_t { 4 };
    auto const all = loadedSpecBinaries();
    auto runs = std::vector<ShiftedSeed> {};
    for (auto const& binary: all)
    {
        if (binary.comparison == SpecComparison::NotCompared
            || isExcludedSpecModule(binary.path.string(), Lane::Production))
            continue;
        for (auto const shift: std::views::iota(uint64_t { 1 }, SeedShifts + 1))
            runs.push_back(ShiftedSeed { .binary = &binary, .shift = shift });
    }
    // Where the compiled engine's relaxed choices are not the deterministic profile's (arm64's fused madd,
    // P5b Decision D14), it is compared against a reference at its own choices, and the interpreters against
    // one at the profile, as requireLaneAgreement() does: two runs.
    auto const policy = compiledRelaxedPolicy();
    using Participants = std::vector<Participant>;
    auto const participantSets =
        hasCompiledEngine() && !(policy == numerics::RelaxedChoicePolicy::deterministic())
            ? std::vector<Participants> { participantsOf(Engines::Interpreters, Lane::Production),
                                          participantsOf(Engines::Compiled, Lane::Production, policy) }
            : std::vector<Participants> { everyEngine(Lane::Production) };
    auto failures = std::vector<std::string> {};
    for (auto const& [binary, shift]:
         sampledPartOf(std::span<ShiftedSeed const> { runs }, thisEntrysPart(), [](ShiftedSeed const& run) {
             return costOf(run.binary->path);
         }))
    {
        auto const seed = seedBytes(binary->seed + shift);
        for (auto const& participants: participantSets)
        {
            auto const runner =
                DifferentialRunner { participants,          Lane::Production, FuzzLimits,
                                     interruptionFor(seed), EveryRunObserved, ArgumentFloats::NanFree };
            if (auto const outcome = runner.run(binary->bytes, seed); !outcome)
                failures.push_back(std::format("{} (shift {}): {} diverges in {}: expected {}, got {}",
                                               binary->path.string(),
                                               shift,
                                               outcome.error().participant,
                                               outcome.error().field,
                                               outcome.error().expected,
                                               outcome.error().actual));
        }
    }
    for (auto const& failure: failures)
        UNSCOPED_INFO(failure);
    CHECK(failures.empty());
}

TEST_CASE("Differential.reportsAPlantedDivergence")
{
    // A participant whose every call spends one step more: what a budget of maxSteps − 1 compares as.
    auto const module = compiled(R"(
        (module (func (export "count") (param i32) (result i32) (local i32)
          (loop $again
            (local.set 1 (i32.add (local.get 1) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get 1) (i32.const 10))))
          (local.get 1)))
    )");
    auto planted = perturbed("planted",
                             [](runtime::Store& store,
                                runtime::ICodeExecutor& /*inner*/,
                                runtime::FuncAddr /*function*/,
                                std::span<runtime::Value> /*results*/,
                                std::expected<void, runtime::Abrupt>& /*outcome*/) {
                                 // One step more than the reference charged: a FunctionEntry poll of its own.
                                 [[maybe_unused]] auto const polled =
                                     store.poll(runtime::PollSite::FunctionEntry);
                             });
    auto const runner = DifferentialRunner {
        { referenceParticipant(), std::move(planted) }, Lane::Deterministic, FuzzLimits, InterruptionPlan {}
    };
    auto const outcome = runner.run(module, {});
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().field == "steps");
    CHECK(outcome.error().participant.starts_with("planted"));
    CHECK(outcome.error().expected != outcome.error().actual);
}

namespace
{

/// Relaxed SIMD operators on operands where their choices differ (numerics/RelaxedResults.hpp): an index past
/// 15 with its top bit clear, NaNs and out-of-range floats, a mask lane neither all ones nor all zeros,
/// 0x8000², a second dot operand past i7, NaNs and zeros of both signs, a fused multiply-add's tie, and a
/// negated product of subnormals that rounds to +0 unfused and stays below zero fused (-0 once added to +0).
constexpr auto RelaxedChoicesModule = std::string_view { R"(
    (module
      (func (export "swizzle") (result v128)
        (i8x16.relaxed_swizzle (v128.const i8x16 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16)
                               (v128.const i8x16 16 17 31 64 127 0x8F 0 15 32 48 1 2 3 4 5 6)))
      (func (export "truncS") (result v128)
        (i32x4.relaxed_trunc_f32x4_s (v128.const f32x4 nan 3e9 -3e9 1.5)))
      (func (export "truncU") (result v128)
        (i32x4.relaxed_trunc_f32x4_u (v128.const f32x4 nan -1 5e9 1.5)))
      (func (export "truncSZero") (result v128)
        (i32x4.relaxed_trunc_f64x2_s_zero (v128.const f64x2 nan 3e9)))
      (func (export "truncUZero") (result v128)
        (i32x4.relaxed_trunc_f64x2_u_zero (v128.const f64x2 nan -1)))
      (func (export "laneselect") (result v128)
        (i32x4.relaxed_laneselect (v128.const i32x4 1 2 3 4) (v128.const i32x4 5 6 7 8)
                                  (v128.const i32x4 0x80000000 0x7FFFFFFF 0x00FF00FF 0xFFFF0000)))
      (func (export "q15mulr") (result v128)
        (i16x8.relaxed_q15mulr_s (v128.const i16x8 0x8000 0x8000 1 2 3 4 5 6)
                                 (v128.const i16x8 0x8000 0x8000 1 2 3 4 5 6)))
      (func (export "dot") (result v128)
        (i16x8.relaxed_dot_i8x16_i7x16_s (v128.const i8x16 127 127 -128 -128 1 2 3 4 5 6 7 8 9 10 11 12)
                                         (v128.const i8x16 0xFF 0x80 0x80 0x80 1 2 3 4 5 6 7 8 9 10 11 12)))
      (func (export "dotAdd") (result v128)
        (i32x4.relaxed_dot_i8x16_i7x16_add_s
          (v128.const i8x16 127 127 127 127 -128 -128 -128 -128 1 2 3 4 5 6 7 8)
          (v128.const i8x16 0xFF 0xFF 0x80 0x80 0x80 0x80 0x80 0x80 1 2 3 4 5 6 7 8)
          (v128.const i32x4 1 2 3 4)))
      (func (export "min") (result v128)
        (f32x4.relaxed_min (v128.const f32x4 nan 0 -0 1) (v128.const f32x4 1 -0 0 nan)))
      (func (export "madd") (result v128)
        (f32x4.relaxed_madd (v128.const i32x4 0x3F800800 0x3F800800 0x3F800800 0x3F800800)
                            (v128.const i32x4 0x3F800800 0x3F800800 0x3F800800 0x3F800800)
                            (v128.const i32x4 0xBF801000 0xBF801000 0xBF801000 0xBF801000)))
      (func (export "nmadd") (result v128)
        (f64x2.relaxed_nmadd (v128.const i64x2 6 6) (v128.const i64x2 14 14) (v128.const i64x2 0 0))))
)" };

/// The relaxed operators RelaxedChoicesModule holds.
constexpr auto RelaxedChoicesOperators = std::to_array<binary::Opcode>({
    binary::Opcode::I8x16RelaxedSwizzle,
    binary::Opcode::I32x4RelaxedTruncF32x4S,
    binary::Opcode::I32x4RelaxedTruncF32x4U,
    binary::Opcode::I32x4RelaxedTruncF64x2SZero,
    binary::Opcode::I32x4RelaxedTruncF64x2UZero,
    binary::Opcode::I32x4RelaxedLaneselect,
    binary::Opcode::I16x8RelaxedQ15mulrS,
    binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
    binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
    binary::Opcode::F32x4RelaxedMin,
    binary::Opcode::F32x4RelaxedMadd,
    binary::Opcode::F64x2RelaxedNmadd,
});

/// Whether @p policy computes another choice than the deterministic profile for an operator of
/// RelaxedChoicesModule: whether the module tells the two apart.
[[nodiscard]] bool differsInRelaxedChoicesModule(numerics::RelaxedChoicePolicy const& policy)
{
    return std::ranges::any_of(RelaxedChoicesOperators, [&](binary::Opcode opcode) {
        return policy.choiceOf(opcode) != numerics::RelaxedChoicePolicy::deterministic().choiceOf(opcode);
    });
}

} // namespace

TEST_CASE("Differential.everyEngineAgreesAtEachEnginesRelaxedChoices")
{
    // Lane 2 compares compiled Production code with the reference at that code's relaxed choices (P5b
    // Decision D14), and the interpreters, which compute the deterministic profile in both modes, with it at
    // that profile: one runner of every engine, which the live fuzzer runs, agrees on operands where the
    // choices differ. Run at each ISOLINE_CPU_FEATURE_CAP, it holds every x86-64 tier's choices.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    // Not vacuous: the module tells this host's production choices from the profile.
    REQUIRE(differsInRelaxedChoicesModule(compiledRelaxedPolicy()));
    auto const module = compiled(RelaxedChoicesModule);
    for (auto const lane: EveryLane)
    {
        INFO(nameOf(lane) << " lane");
        auto const outcome =
            DifferentialRunner { everyEngine(lane), lane, FuzzLimits, InterruptionPlan {} }.run(module,
                                                                                                seedBytes(1));
        if (!outcome)
            UNSCOPED_INFO(outcome.error().participant << " in " << outcome.error().field << "\n  expected "
                                                      << outcome.error().expected << "\n  actual   "
                                                      << outcome.error().actual);
        REQUIRE(outcome.has_value());
        CHECK(*outcome == Verdict::Agree);
    }
}

TEST_CASE("Differential.findsARelaxedChoiceItsParticipantDoesNotCompute")
{
    // A participant that claims the compiled engine's production choices but computes the profile's: to the
    // runner, what compiled code computing another result than its row's choice is, a finding.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    auto const policy = compiledRelaxedPolicy();
    REQUIRE(differsInRelaxedChoicesModule(policy));
    auto liar = referenceParticipant();
    liar.name = "liar";
    liar.relaxed = policy;
    auto const runner = DifferentialRunner {
        { referenceParticipant(), std::move(liar) }, Lane::Production, FuzzLimits, InterruptionPlan {}
    };
    auto const outcome = runner.run(compiled(RelaxedChoicesModule), seedBytes(1));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().participant.starts_with("liar"));
}

TEST_CASE("Differential.compiledParticipantsComputeTheirTargetsRelaxedChoices")
{
    // Each target's own production choices, whatever the host: arm64's rows on arm64, x86-64's at the
    // target's features (every SimdTierTable row) on x86-64, and the deterministic profile in Deterministic
    // code on both.
    using compiler::machine::Architecture;
    using compiler::machine::TargetDescription;
    auto const deterministic = numerics::RelaxedChoicePolicy::deterministic();
    auto const arm64 = TargetDescription { .architecture = Architecture::Arm64 };
    CHECK(compiledRelaxedPolicyOf(arm64, runtime::ExecutionMode::Production)
          == compiler::arm64::arm64RelaxedPolicy());
    // Fused madd and nmadd on every target (2026-12-11, #90), unfused in the profile: where they differ.
    for (auto const opcode: { binary::Opcode::F32x4RelaxedMadd,
                              binary::Opcode::F32x4RelaxedNmadd,
                              binary::Opcode::F64x2RelaxedMadd,
                              binary::Opcode::F64x2RelaxedNmadd })
    {
        INFO(binary::opcodeInfo(opcode).text);
        auto const fused = [opcode](numerics::RelaxedChoicePolicy const& policy) {
            return numerics::relaxedChoiceRow(opcode, policy.choiceOf(opcode)).parameterValue == 1;
        };
        CHECK(fused(compiler::arm64::arm64RelaxedPolicy()));
        for (auto const& tier: compiler::x86_64::SimdTierTable)
            CHECK(fused(compiler::x86_64::x64RelaxedPolicy(tier.features)));
        CHECK_FALSE(fused(deterministic));
    }
    CHECK(compiledRelaxedPolicyOf(arm64, runtime::ExecutionMode::Deterministic) == deterministic);
    for (auto const& tier: compiler::x86_64::SimdTierTable)
    {
        auto const x64 = TargetDescription { .architecture = Architecture::X64, .features = tier.features };
        CHECK(compiledRelaxedPolicyOf(x64, runtime::ExecutionMode::Production)
              == compiler::x86_64::x64RelaxedPolicy(tier.features));
        CHECK(compiledRelaxedPolicyOf(x64, runtime::ExecutionMode::Deterministic) == deterministic);
    }
    // The participants carry them: the reference and the interpreters the profile, compiled code its own.
    CHECK(referenceParticipant().relaxed == deterministic);
    for (auto const dispatch: interpreter::availableDispatches())
        CHECK(interpreterParticipant(dispatch).relaxed == deterministic);
    if (!hasCompiledEngine())
        return;
    auto const features = execution::HostCpuFeatureProbe {}.features();
    CHECK(compiledParticipant(runtime::ExecutionMode::Production, features).relaxed
          == compiledRelaxedPolicy());
    CHECK(compiledParticipant(runtime::ExecutionMode::Deterministic, features).relaxed == deterministic);
}

TEST_CASE("Differential.comparesAnArm64ParticipantAtArm64sChoices")
{
    // Regression 7 (tests/differential/regressions/7.wasm): arm64's Production code computes f64x2's
    // relaxed_nmadd fused, -0 where the profile's unfused one gives +0, which the live fuzzer's lane 2 took
    // for a divergence. arm64 code runs on an arm64 host alone, so here a participant computing arm64's
    // choices stands in for it, the reference at them: compared at its own choices it agrees, and held to
    // the profile's it differs, so the module tells the two apart.
    auto const module = readModule(sourceDirectory() / "tests" / "differential" / "regressions" / "7.wasm");
    REQUIRE(module.has_value());
    auto const arm64 = compiledRelaxedPolicyOf(
        compiler::machine::TargetDescription { .architecture = compiler::machine::Architecture::Arm64 },
        runtime::ExecutionMode::Production);
    auto const standIn = [&](numerics::RelaxedChoicePolicy const& claimed) {
        auto participant = referenceParticipant(arm64);
        participant.name = "arm64-stand-in";
        participant.relaxed = claimed;
        return participant;
    };
    auto const runAt = [&](numerics::RelaxedChoicePolicy const& claimed) {
        return DifferentialRunner {
            { referenceParticipant(), standIn(claimed) }, Lane::Production, FuzzLimits, InterruptionPlan {}
        }.run(*module, seedBytes(7), ModuleNans::Canonical);
    };
    auto const atItsOwn = runAt(arm64);
    if (!atItsOwn)
        UNSCOPED_INFO(atItsOwn.error().participant << " in " << atItsOwn.error().field << "\n  expected "
                                                   << atItsOwn.error().expected << "\n  actual   "
                                                   << atItsOwn.error().actual);
    REQUIRE(atItsOwn.has_value());
    CHECK(*atItsOwn == Verdict::Agree);
    auto const atTheProfiles = runAt(numerics::RelaxedChoicePolicy::deterministic());
    REQUIRE_FALSE(atTheProfiles.has_value());
    CHECK(atTheProfiles.error().participant.starts_with("arm64-stand-in"));
}

TEST_CASE("Differential.comparesEveryObservable")
{
    auto const module = compiled(PerturbedModule);
    auto const rows = perturbations();
    // One perturbation per field, and a field per perturbation; but for "states", which only a traced
    // participant has (Differential.findsAStateThatDiffers).
    REQUIRE(rows.size() + 1 == ObservationFields.size());
    for (auto const& field: ObservationFields)
    {
        if (field.name == "states")
            continue;
        auto const row = std::ranges::find(rows, field.name, &PerturbationRow::field);
        REQUIRE(row != rows.end());
        INFO("field " << field.name);
        auto const runner =
            DifferentialRunner { { referenceParticipant(), perturbed("perturbed", row->perturbation) },
                                 Lane::Deterministic,
                                 FuzzLimits,
                                 InterruptionPlan {} };
        auto const outcome = runner.run(module, seedBytes(1));
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().field == field.name);
        CHECK(outcome.error().expected != outcome.error().actual);
    }
}

TEST_CASE("Differential.findsAStateThatDiffers")
{
    // The reference, and the reference whose observer is told a depth too large at one instruction: every
    // outcome is equal, and only the states tell them apart.
    class WrongDepth final: public runtime::ICodeExecutor, public reference::IInstructionObserver
    {
      public:
        explicit WrongDepth(reference::IInstructionObserver& observer): _observer { observer } {}

        void before(runtime::IDebuggedInvocation& invocation, uint32_t depth) override
        {
            constexpr auto Wrong = 5;
            _observer.before(invocation, depth + (_stop++ == Wrong ? 1 : 0));
        }

        void ended(runtime::IDebuggedInvocation const& invocation) noexcept override
        {
            _observer.ended(invocation);
        }

        [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner.engine(); }

        [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
            runtime::Store& store,
            runtime::FuncAddr function,
            std::span<runtime::Value const> const& args,
            std::span<runtime::Value> const& results) override
        {
            return _inner.invoke(store, function, args, results);
        }

      private:
        reference::IInstructionObserver& _observer;
        int _stop = 0;
        reference::ReferenceInterpreter _inner { static_cast<reference::IInstructionObserver&>(*this) };
    };
    auto participants = std::vector { debugCodeParticipants(Lane::Deterministic).front() };
    participants.push_back(participants.front());
    participants.back().name = "wrong-depth";
    participants.back().makeTracedExecutor = [](runtime::StoreLimits const& /*limits*/,
                                                reference::IInstructionObserver& observer) {
        return std::make_unique<WrongDepth>(observer);
    };
    auto const runner =
        DifferentialRunner { std::move(participants), Lane::Deterministic, FuzzLimits, InterruptionPlan {} };
    auto const outcome = runner.run(compiled(PerturbedModule), seedBytes(1));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().field == "states");
    CHECK(outcome.error().expected.contains("; stop 5: depth 1\n"));
    CHECK(outcome.error().actual.contains("; stop 5: depth 2\n"));
}

TEST_CASE("Differential.debugCodeAgreesInOutcomesAndStates")
{
    // Every engine's outcomes, and debug code's states beside them.
    for (auto const lane: { Lane::Deterministic, Lane::Production })
    {
        auto participants = debugCodeParticipants(lane);
        CHECK(participants.size() == interpreter::availableDispatches().size() + 1);
        participants.insert(participants.begin(), referenceParticipant());
        auto const runner = DifferentialRunner { participants, lane, FuzzLimits, InterruptionPlan {} };
        auto const module = compiled(PerturbedModule);
        requireNoFinding(runner.run(module, seedBytes(1)), "the perturbed module");
        auto const observed = runner.observe(module, seedBytes(1));
        REQUIRE(observed.has_value());
        for (auto const& observation: *observed)
        {
            REQUIRE(observation.observation.has_value());
            auto const& states = observation.observation->calls.back().states;
            CHECK(states.has_value() == (observation.participant != "reference"));
            CHECK((!states || states->count > 5));
        }
    }
}

TEST_CASE("Differential.debugCodeAgreesOnAtomics")
{
    // Debug code takes no Atomic poll: beside the plain reference, which takes them when it is observed, the
    // module is not observed at all. run() compares no module with atomics, so it is loaded here.
    auto const bytes = compiled(R"((module (memory 1)
        (func (export "add") (param i32) (result i32)
            (i32.atomic.rmw.add (i32.const 8) (local.get 0)))))");
    auto const module = isoline::validate::ValidatedModule::load(bytes,
                                                                 isoline::FeatureSet::all(),
                                                                 isoline::binary::DecodeLimits {},
                                                                 isoline::validate::BodyOrder::InSectionOrder,
                                                                 isoline::FeatureSet::none());
    REQUIRE(module.has_value());
    auto const seed = seedBytes(1);
    auto const runnerOf = [](std::vector<Participant> participants) {
        return DifferentialRunner {
            std::move(participants), Lane::Deterministic, FuzzLimits, InterruptionPlan {}
        };
    };
    // Alone, the reference is observed too.
    CHECK(runnerOf({ referenceParticipant() }).observe(*module, seed).size() == 2);

    auto participants = debugCodeParticipants(Lane::Deterministic);
    participants.insert(participants.begin(), referenceParticipant());
    auto const count = participants.size();
    auto const runner = runnerOf(std::move(participants));
    auto const observed = runner.observe(*module, seed);
    CHECK(observed.size() == count);
    requireNoFinding(runner.compare(bytes, seed, observed), "a module with an atomic");
}

TEST_CASE("Differential.agreesWithItself")
{
    // The perturbed module, unperturbed: the reference twice, and every engine.
    auto const module = compiled(PerturbedModule);
    auto const twice = DifferentialRunner { { referenceParticipant(), referenceParticipant() },
                                            Lane::Deterministic,
                                            FuzzLimits,
                                            InterruptionPlan {} };
    CHECK(twice.run(module, seedBytes(1)).has_value());
    requireAgreement(module, seedBytes(1), InterruptionPlan {}, "the perturbed module");
}

TEST_CASE("Differential.boundsAThrowingModulesSteps")
{
    // A module that throws runs with ThrowingModuleSteps, as each throw on a full arena sweeps it (the fuzz
    // smoke's timeouts, tests/fuzz/regressions/differential/timeout-sweep-per-throw-*.bin); every other, and
    // one the harness does not compare, with FuzzLimits.
    CHECK(fuzzLimitsFor(compiled(PerturbedModule)).maxSteps == ThrowingModuleSteps);
    CHECK(fuzzLimitsFor(
              compiled(R"((module (tag $tag) (func (export "f") (param exnref) (throw_ref (local.get 0)))))"))
              .maxSteps
          == ThrowingModuleSteps);
    CHECK(fuzzLimitsFor(compiled(R"((module (func (export "f") (result i32) (i32.const 1))))")).maxSteps
          == FuzzLimits.maxSteps);
    auto const garbage = std::to_array<std::byte>({ std::byte { 0xFF } });
    CHECK(fuzzLimitsFor(garbage).maxSteps == FuzzLimits.maxSteps);
    STATIC_CHECK(ThrowingModuleSteps < FuzzLimits.maxSteps);
}

TEST_CASE("Differential.boundsALongBodysSteps")
{
    // A step is a poll, and a body runs straight through at most once between two: a module whose longest
    // body has n instructions runs FuzzInstructionBudget / n steps (the fuzz smoke's timeout,
    // tests/fuzz/regressions/differential/timeout-long-body-tail-call.bin: 100 straight-line instructions and
    // a tail call to itself). A short body keeps FuzzLimits'.
    auto body = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 199))
        body += " (local.set 0 (i32.add (local.get 0) (i32.const 1)))";
    auto const module = compiled("(module (func (export \"f\") (param i32) (result i32)" + body
                                 + " (return_call 0 (local.get 0))))");
    auto const loaded = loadForComparison(module);
    REQUIRE(loaded.has_value());
    auto const length = (*loaded)->module().code.front().body.size();
    REQUIRE(FuzzInstructionBudget / length < FuzzLimits.maxSteps);
    CHECK(fuzzLimitsFor(module).maxSteps == FuzzInstructionBudget / length);
    CHECK(fuzzLimitsFor(compiled(R"((module (func (export "f") (result i32) (i32.const 1))))")).maxSteps
          == FuzzLimits.maxSteps);
    STATIC_CHECK(FuzzInstructionBudget / 20 >= FuzzLimits.maxSteps);
}

TEST_CASE("Differential.boundsTheHostsReentries")
{
    // Each entry of f calls the re-entering import three times, so that re-entry fans out to 3^8 host calls
    // under the nested-invocation limit: the recording host makes MaxReentriesPerCall of them per call, and
    // records each one past the budget as skipped (the fuzz smoke's timeout,
    // tests/fuzz/regressions/differential/timeout-reentry-fanout.bin).
    auto const module = compiled(R"((module
        (import "env" "reenter" (func $reenter (param i32) (result i32)))
        (func (export "f") (param i32) (result i32)
            (drop (call $reenter (local.get 0)))
            (drop (call $reenter (local.get 0)))
            (call $reenter (local.get 0)))))");
    auto const runner = DifferentialRunner {
        { referenceParticipant() }, Lane::Deterministic, FuzzLimits, InterruptionPlan {}
    };
    auto const observed = runner.observe(module, seedBytes(1));
    REQUIRE(observed.has_value());
    REQUIRE_FALSE(observed->empty());
    REQUIRE(observed->front().observation.has_value());
    auto const& calls = observed->front().observation->calls;
    REQUIRE_FALSE(calls.empty());
    for (auto const& call: calls)
    {
        auto const reentries = std::ranges::count_if(call.hostTrace, [](std::string const& line) {
            return line.contains(" reenters ") && !line.contains("reenters nothing");
        });
        auto const skipped = std::ranges::count_if(call.hostTrace, [](std::string const& line) {
            return line.contains("re-entry budget is spent");
        });
        auto const budget = static_cast<std::ptrdiff_t>(MaxReentriesPerCall);
        CHECK(reentries == budget);
        CHECK(skipped > 0);
    }
}

TEST_CASE("Differential.reportsARefusedLowering")
{
    auto const module = compiled(R"((module (func (export "f"))))");
    auto refusing = interpreterParticipant(interpreter::Dispatch::Switch);
    refusing.lowerModule = [](std::shared_ptr<validate::ValidatedModule const> const& /*module*/,
                              runtime::ExecutionMode /*mode*/) {
        return LoweredCode { std::unexpected { LoweringRefusal::Refused } };
    };
    auto const runner = DifferentialRunner {
        { referenceParticipant(), std::move(refusing) }, Lane::Production, FuzzLimits, InterruptionPlan {}
    };
    auto const outcome = runner.run(module, {});
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().field == "lowering");
    CHECK(outcome.error().actual == "refused to lower");
}

TEST_CASE("Differential.leavesOutWhatItCannotCompare")
{
    auto const invalid = std::vector<std::byte> { std::byte { 0 }, std::byte { 'a' } };
    auto const loaded = loadForComparison(invalid);
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error() == Applicability::Invalid);
    auto const concrete = compiled(R"(
        (module (type $t (func)) (import "env" "f" (func (param (ref null $t)))))
    )");
    auto const unsupported = loadForComparison(concrete);
    REQUIRE_FALSE(unsupported.has_value());
    CHECK(unsupported.error() == Applicability::UnsupportedImport);
    // Not compared, so every participant agrees.
    auto const runner = DifferentialRunner {
        everyEngine(Lane::Deterministic), Lane::Deterministic, FuzzLimits, InterruptionPlan {}
    };
    CHECK(runner.run(invalid, {}).has_value());
}

TEST_CASE("Differential.memoryDigestReadsLittleEndianWords")
{
    // memoryDigest() reads its words a block at a time: whatever the size (whole blocks, the words left and
    // the bytes past the last word), it digests what a word-by-word reading of little-endian words does.
    constexpr auto Basis = uint64_t { 0xcbf2'9ce4'8422'2325 };
    constexpr auto Prime = uint64_t { 0x0000'0100'0000'01b3 };
    auto const byteAt = [](std::size_t index) {
        return static_cast<std::byte>(((index * 131U) + 7U) & 0xffU);
    };
    for (auto const size: { std::size_t { 0 },
                            std::size_t { 5 },
                            std::size_t { 8 },
                            std::size_t { 4096 },
                            std::size_t { 4096 + 8 + 3 },
                            std::size_t { (3 * 4096) + 4088 + 7 } })
    {
        INFO("size " << size);
        auto bytes = std::vector<std::byte>(size);
        for (auto const index: std::views::iota(std::size_t { 0 }, size))
            bytes[index] = byteAt(index);
        auto expected = Basis;
        auto const words = size / 8;
        for (auto const index: std::views::iota(std::size_t { 0 }, words))
        {
            auto word = uint64_t { 0 };
            for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 8 }))
                word |= std::to_integer<uint64_t>(bytes[(index * 8) + byte]) << (8U * byte);
            expected = (expected ^ word) * Prime;
            expected ^= expected >> 29U;
        }
        for (auto const index: std::views::iota(words * 8, size))
            expected = (expected ^ std::to_integer<uint64_t>(bytes[index])) * Prime;
        expected = (expected ^ uint64_t { size }) * Prime;
        CHECK(memoryDigest(bytes) == expected);
    }
}

TEST_CASE("Differential.interruptAtKthPollAgrees", "[memory]")
{
    // 64 MiB, the whole of FuzzLimits' memory, filled by one memory.fill: 1'024 granules, each polled first.
    // Each call fills with its own number, one more than the call before. The complete calls fill all of it
    // (1, then 2); the interrupted call after them polls first at its FunctionEntry, so its 300th poll is the
    // one before granule 299, and it has written 298 granules of 3 when the interrupt ends it.
    constexpr auto Pages = 1'024;
    constexpr auto Granule = std::size_t { 65'536 };
    constexpr auto InterruptAt = uint64_t { 300 };
    auto const module = compiled(std::format(R"(
        (module (memory {}) (global $value (mut i32) (i32.const 0))
          (func (export "fill")
            (global.set $value (i32.add (global.get $value) (i32.const 1)))
            (memory.fill (i32.const 0) (global.get $value) (i32.const {}))))
    )",
                                             Pages,
                                             Pages * Granule));
    auto const plan = InterruptionPlan { .interruptAtPoll = InterruptAt };
    requireAgreement(module, {}, plan, "the 64 MiB fill");

    auto const runner =
        DifferentialRunner { everyEngine(Lane::Deterministic), Lane::Deterministic, FuzzLimits, plan };
    auto const observations = runner.observe(module, {});
    REQUIRE(observations.has_value());
    auto expected = std::vector<std::byte>(Pages * Granule, std::byte { DifferentialRunner::CallRounds });
    std::ranges::fill(std::span { expected }.first((InterruptAt - 2) * Granule),
                      std::byte { DifferentialRunner::CallRounds + 1 });
    auto const prefix = memoryDigest(expected);
    for (auto const& observation: *observations)
    {
        if (observation.mode != ObservationMode::Observed)
            continue;
        INFO(observation.participant);
        REQUIRE(observation.observation.has_value());
        // The planned call is the last one, after every complete call.
        auto const& first = observation.observation->calls.back();
        CHECK(first.outcome
              == CallOutcome { runtime::Abrupt { runtime::Trap { runtime::TrapCode::Interrupted } } });
        CHECK(first.polls[std::to_underlying(runtime::PollSite::BulkGranule)] == InterruptAt - 1);
        REQUIRE(first.memoryHashes.size() == 1);
        CHECK(first.memoryHashes.front() == prefix);
    }
}

TEST_CASE("Differential.interruptsOnlyItsCall")
{
    // The planned call comes after every complete call, so the complete ones keep their polls: ten
    // iterations, nine back-edges each. Only the observed mode has an observer to interrupt with.
    auto const module = compiled(R"(
        (module (func (export "count") (param i32) (result i32) (local i32)
          (loop $again
            (local.set 1 (i32.add (local.get 1) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get 1) (i32.const 10))))
          (local.get 1)))
    )");
    auto const runner = DifferentialRunner {
        { referenceParticipant() }, Lane::Deterministic, FuzzLimits, InterruptionPlan { .interruptAtPoll = 3 }
    };
    auto const observations = runner.observe(module, seedBytes(1));
    REQUIRE(observations.has_value());
    for (auto const& observation: *observations)
    {
        INFO(describe(observation.mode));
        REQUIRE(observation.observation.has_value());
        auto const& calls = observation.observation->calls;
        auto const interrupted = observation.mode == ObservationMode::Observed;
        REQUIRE(calls.size() == DifferentialRunner::CallRounds + (interrupted ? 1U : 0U));
        for (auto const& call: std::span { calls }.first(DifferentialRunner::CallRounds))
        {
            CHECK(call.outcome == CallOutcome { std::vector<runtime::Value> { runtime::I32 { 10 } } });
            if (interrupted)
                CHECK(call.polls[std::to_underlying(runtime::PollSite::LoopBackEdge)] == 9);
        }
        if (interrupted)
        {
            CHECK(calls.back().outcome
                  == CallOutcome { runtime::Abrupt { runtime::Trap { runtime::TrapCode::Interrupted } } });
            CHECK(calls.back().polls[std::to_underlying(runtime::PollSite::LoopBackEdge)] == 2);
        }
    }
}

TEST_CASE("Differential.reportsTheFirstDifferingOffset")
{
    // One byte of memory 0 changed, 0x1234 into it: the divergence names the memory, the offset and both
    // bytes, which a digest alone does not show.
    auto const module = compiled(PerturbedModule);
    auto planted = perturbed("planted",
                             [](runtime::Store& store,
                                runtime::ICodeExecutor& /*inner*/,
                                runtime::FuncAddr function,
                                std::span<runtime::Value> /*results*/,
                                std::expected<void, runtime::Abrupt>& /*outcome*/) {
                                 auto const memory = instanceOf(store, function).memories.front();
                                 store.memory(memory).bytes()[0x1234] = std::byte { 0x5a };
                             });
    auto const runner = DifferentialRunner {
        { referenceParticipant(), std::move(planted) }, Lane::Deterministic, FuzzLimits, InterruptionPlan {}
    };
    auto const outcome = runner.run(module, seedBytes(1));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().field == "memoryHashes");
    CHECK(outcome.error().expected.contains("memory 0 offset 0x1234: 0x00"));
    CHECK(outcome.error().actual.contains("memory 0 offset 0x1234: 0x5a"));
}

TEST_CASE("Differential.agreesOnTheEdges")
{
    // The hard edges, written by hand: calls to the depth limit, accesses at the bounds, bulk operations of
    // many granules, exceptions through many frames and sweeps, host imports, numbers at their edges, and
    // every branch to a loop. Each with seeds that pick other arguments, and an interrupted call after the
    // rest.
    constexpr auto Seeds = uint64_t { 8 };
    auto edges = std::vector<std::filesystem::path> {};
    for (auto const& entry:
         std::filesystem::directory_iterator { sourceDirectory() / "tests" / "differential" / "edges" })
    {
        if (entry.path().extension() == ".wat")
            edges.push_back(entry.path());
    }
    std::ranges::sort(edges);
    REQUIRE(edges.size() >= 8);
    for (auto const& path: edges)
    {
        auto const module = readModule(path);
        REQUIRE(module.has_value());
        REQUIRE(loadForComparison(*module).has_value());
        for (auto const seed: std::views::iota(uint64_t { 0 }, Seeds))
        {
            auto const bytes = seedBytes(seed);
            requireAgreement(*module,
                             bytes,
                             interruptionFor(bytes),
                             std::format("{} seed {}", path.string(), seed),
                             EdgeLimits);
        }
    }
}

namespace
{

/// The provider of the cross-instance pair: a function of its own instance, which reads its own global, and
/// a table holding it.
constexpr auto CrossInstanceProvider = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (global $mark (mut i32) (i32.const 2000))
  (func $theirs (export "theirs") (param i32) (result i32) (i32.add (local.get 0) (global.get $mark)))
  (table (export "table") 1 funcref)
  (elem (i32.const 0) func $theirs)
))" };

/// The consumer of the cross-instance pair: each export calls (call_ref, call_indirect or call) a function
/// of its own that tail-calls the provider's, which returns to the export with the provider's context in the
/// context register; the export then reads its own global, so it reads the provider's unless the context is
/// reloaded after the call (P5b Decision D7).
constexpr auto CrossInstanceConsumer = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (import "provider" "theirs" (func $theirs (type $unary)))
  (import "provider" "table" (table $theirsTable 1 funcref))
  (global $mine (mut i32) (i32.const 7))
  (table $mineTable 3 funcref)
  (elem (table $mineTable) (i32.const 0) func $viaTable $viaReference $viaImport)
  (elem declare func $theirs $viaTable $viaReference $viaImport)
  (func $viaTable (param i32) (result i32)
    (return_call_indirect $theirsTable (type $unary) (local.get 0) (i32.const 0)))
  (func $viaReference (param i32) (result i32) (return_call_ref $unary (local.get 0) (ref.func $theirs)))
  (func $viaImport (param i32) (result i32) (return_call $theirs (local.get 0)))
  (func (export "callRefThenTableTail") (param i32) (result i32)
    (i32.add (call_ref $unary (local.get 0) (ref.func $viaTable)) (global.get $mine)))
  (func (export "callRefThenReferenceTail") (param i32) (result i32)
    (i32.add (call_ref $unary (local.get 0) (ref.func $viaReference)) (global.get $mine)))
  (func (export "callRefThenImportTail") (param i32) (result i32)
    (i32.add (call_ref $unary (local.get 0) (ref.func $viaImport)) (global.get $mine)))
  (func (export "callRefOfTheImport") (param i32) (result i32)
    (i32.add (call_ref $unary (local.get 0) (ref.func $theirs)) (global.get $mine)))
  (func (export "callIndirectThenTail") (param i32) (result i32)
    (i32.add (call_indirect $mineTable (type $unary) (local.get 0) (i32.rem_u (local.get 0) (i32.const 3)))
             (global.get $mine)))
  (func (export "callThenTail") (param i32) (result i32)
    (i32.add (call $viaReference (local.get 0)) (global.get $mine)))
))" };

/// The arguments each export of the cross-instance consumer is called with.
constexpr auto CrossInstanceArguments = std::to_array<uint32_t>({ 0, 1, 2, 41, 0xFFFF'FFFB });

/// The hand-written cross-instance pair (instancePairCalls()).
[[nodiscard]] InstancePair crossInstancePair()
{
    return InstancePair { .provider = std::string { CrossInstanceProvider },
                          .consumer = std::string { CrossInstanceConsumer } };
}

} // namespace

TEST_CASE("Differential.tailAndReferenceCorpusAgrees")
{
    // P5b-a's features, written by hand (tests/differential/tail-and-reference/): tail calls of every kind
    // and with stack arguments, typed function references and their branches and traps, and wide arithmetic,
    // on the reference, the interpreter and the compiled engine, in both lanes, with seeds that pick other
    // arguments and an interrupted call after the rest. Each module is compared, never refused by the
    // compiled engine. And a pair of instances, whose calls return from a tail call into the other instance,
    // agrees call by call. Lane 1 runs under qemu on arm64 as well (scripts/arm64-cross.sh).
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    constexpr auto Seeds = uint64_t { 8 };
    auto corpus = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { sourceDirectory() / "tests" / "differential"
                                                                  / "tail-and-reference" })
    {
        if (entry.path().extension() == ".wat")
            corpus.push_back(entry.path());
    }
    std::ranges::sort(corpus);
    REQUIRE(corpus.size() >= 3);
    for (auto const& path: corpus)
    {
        INFO(path.string());
        auto const module = readModule(path);
        REQUIRE(module.has_value());
        REQUIRE(loadForComparison(*module).has_value());
        for (auto const seed: std::views::iota(uint64_t { 0 }, Seeds))
        {
            auto const bytes = seedBytes(seed);
            for (auto const lane: EveryLane)
            {
                auto const participants = everyEngine(lane);
                CHECK(participants.size() >= 3U);
                auto const runner =
                    DifferentialRunner { participants, lane, EdgeLimits, interruptionFor(bytes) };
                auto const outcome = runner.run(*module, bytes);
                requireNoFinding(outcome, std::format("{} seed {}", path.string(), seed));
                INFO(path.string() << " seed " << seed);
                CHECK(verdictOf(outcome) != Verdict::Inconclusive);
            }
        }
    }

    for (auto const lane: EveryLane)
    {
        auto const participants = everyEngine(lane);
        auto const expected =
            instancePairCalls(participants.front(), lane, crossInstancePair(), CrossInstanceArguments);
        REQUIRE(expected.has_value());
        // Six exports, each called with every argument, and the two instances' states: the pair instantiated.
        CHECK(expected->size() == (6 * CrossInstanceArguments.size()) + 2);
        for (auto const& participant: participants | std::views::drop(1))
        {
            INFO(participant.name << " in lane " << nameOf(lane));
            auto const actual =
                instancePairCalls(participant, lane, crossInstancePair(), CrossInstanceArguments);
            REQUIRE(actual.has_value());
            CHECK(*actual == *expected);
        }
    }
}

TEST_CASE("Differential.reachesTheEdges")
{
    // The edge modules' arguments reach what they are written for: the call depth, the step limit, a refused
    // grow, a trap at a bound, a sweep, an interrupt, host re-entry to the nesting limit, and host writes.
    // Counted over the reference's observed runs.
    auto reach = Reach {};
    for (auto const& entry:
         std::filesystem::directory_iterator { sourceDirectory() / "tests" / "differential" / "edges" })
    {
        if (entry.path().extension() != ".wat")
            continue;
        auto const module = readModule(entry.path());
        REQUIRE(module.has_value());
        for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
        {
            auto const bytes = seedBytes(seed);
            auto const runner = DifferentialRunner {
                { referenceParticipant() }, Lane::Deterministic, EdgeLimits, interruptionFor(bytes)
            };
            auto const observations = runner.observe(*module, bytes);
            REQUIRE(observations.has_value());
            for (auto const& observation: *observations)
            {
                if (observation.observation)
                    reach.add(*observation.observation);
            }
        }
    }
    INFO(describe(reach));
    for (auto const code: { runtime::TrapCode::CallStackExhausted,
                            runtime::TrapCode::StepLimitExceeded,
                            runtime::TrapCode::OutOfBoundsMemoryAccess,
                            runtime::TrapCode::OutOfBoundsTableAccess,
                            runtime::TrapCode::UndefinedElement,
                            runtime::TrapCode::UninitializedElement,
                            runtime::TrapCode::IntegerDivideByZero,
                            runtime::TrapCode::InvalidConversionToInteger,
                            runtime::TrapCode::NullExceptionReference,
                            runtime::TrapCode::Interrupted })
    {
        INFO("trap " << runtime::specMessage(code));
        CHECK(reach.traps[std::to_underlying(code)] > 0);
    }
    CHECK(reach.refusedGrowth > 0);
    CHECK(reach.thrown > 0);
    CHECK(reach.hostFailures > 0);
    CHECK(reach.bulkGranules > 0);
    CHECK(reach.unwinds > 0);
    CHECK(reach.collections > 0);
    // The host re-enters the guest, as deep as the store's nested invocations go, and writes the caller's
    // memory between the guest's own accesses.
    CHECK(reach.reentries > 0);
    CHECK(reach.nestingExhausted > 0);
    CHECK(reach.hostWrites > 0);
}

namespace
{

/// A module of one export per place a NaN is observed: a result, a global, and memory 0, each the NaN 0 /
/// 0 makes, canonical in every engine of P4.
constexpr auto NanModule = std::string_view { R"(
(module
  (memory 1)
  (global $nan (mut f32) (f32.const 0))
  (func (export "result") (result f32) (f32.div (f32.const 0) (f32.const 0)))
  (func (export "global") (global.set $nan (f32.div (f32.const 0) (f32.const 0))))
  (func (export "store") (f32.store (i32.const 0) (f32.div (f32.const 0) (f32.const 0))))
  (func (export "integer") (i32.store (i32.const 8) (i32.const 0x7FC00000)))
))" };

/// The bits of a NaN other than the canonical one, its payload's low bit set: what an engine that leaves
/// a NaN as the CPU made it may observe.
constexpr auto OtherNan = uint32_t { 0x7FC0'0001 };

/// The places NanModule's NaN is observed, each a perturbation that turns its canonical NaN into
/// OtherNan.
struct NanPlacement
{
    std::string_view name;     ///< Where.
    Perturbation perturbation; ///< What turns it.
};

[[nodiscard]] std::vector<NanPlacement> nanPlacements()
{
    return {
        { .name = "result",
          .perturbation =
              [](runtime::Store& /*store*/,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr /*function*/,
                 std::span<runtime::Value> results,
                 std::expected<void, runtime::Abrupt>& outcome) {
                  if (outcome && !results.empty())
                      std::get<runtime::F32>(results.front()).bits = OtherNan;
              } },
        { .name = "global",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  auto& global = store.global(instanceOf(store, function).globals.front());
                  if (std::get<runtime::F32>(global.value()).bits == numerics::CanonicalNanF32)
                      global.assign(runtime::F32 { OtherNan });
              } },
        { .name = "memory",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // The same bits as the result's, stored: little-endian, the payload's low byte first.
                  auto const bytes = store.memory(instanceOf(store, function).memories.front()).bytes();
                  if (bytes[3] == std::byte { 0x7F } && bytes[2] == std::byte { 0xC0 }
                      && bytes[0] == std::byte {})
                      bytes[0] = std::byte { OtherNan & 0xFFU };
              } },
        { .name = "integer store",
          .perturbation =
              [](runtime::Store& store,
                 runtime::ICodeExecutor& /*inner*/,
                 runtime::FuncAddr function,
                 std::span<runtime::Value> /*results*/,
                 std::expected<void, runtime::Abrupt>& /*outcome*/) {
                  // The same bits, but an i32.store wrote them: a NaN's bits, not a NaN.
                  auto const bytes = store.memory(instanceOf(store, function).memories.front()).bytes();
                  if (bytes[11] == std::byte { 0x7F } && bytes[10] == std::byte { 0xC0 }
                      && bytes[8] == std::byte {})
                      bytes[8] = std::byte { OtherNan & 0xFFU };
              } },
    };
}

/// The verdict of NanModule in @p lane, of @p nans, when @p placement's NaN is OtherNan in a participant.
[[nodiscard]] std::expected<Verdict, Divergence> runWithOtherNan(NanPlacement const& placement,
                                                                 Lane lane,
                                                                 ModuleNans nans)
{
    auto const module = compiled(NanModule);
    auto const runner = DifferentialRunner {
        { referenceParticipant(), perturbed("other-nan", placement.perturbation) }, lane, FuzzLimits, {}
    };
    return runner.run(module, seedBytes(1), nans);
}

TEST_CASE("Differential.exactPeersAgreeBitForBit")
{
    // A participant with an exact peer is compared with it exactly in every lane: a NaN payload the lane
    // tolerates against the reference is a Finding between the two, as between explicit and guard-page code
    // of one code generator on one CPU.
    auto const placements = nanPlacements();
    auto const result = std::ranges::find(placements, std::string_view { "result" }, &NanPlacement::name);
    REQUIRE(result != placements.end());
    auto const peer = perturbed("peer",
                                [](runtime::Store& /*store*/,
                                   runtime::ICodeExecutor& /*inner*/,
                                   runtime::FuncAddr /*function*/,
                                   std::span<runtime::Value> /*results*/,
                                   std::expected<void, runtime::Abrupt>& /*outcome*/) {});
    auto other = perturbed("other-nan", result->perturbation);
    auto const module = compiled(NanModule);
    auto const unpeered =
        DifferentialRunner { { referenceParticipant(), peer, other }, Lane::Production, FuzzLimits, {} };
    CHECK(verdictOf(unpeered.run(module, seedBytes(1))) == Verdict::NanPayload);
    other.exactPeer = "peer";
    auto const peered =
        DifferentialRunner { { referenceParticipant(), peer, other }, Lane::Production, FuzzLimits, {} };
    auto const outcome = peered.run(module, seedBytes(1));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().participant.starts_with("other-nan"));
    CHECK(outcome.error().field == "outcome");
}

/// The target of @p description selecting by @p table: its architecture's testing::TableTarget.
template <typename TableTarget, typename Row>
[[nodiscard]] std::shared_ptr<compiler::machine::ITarget const> tableTargetOf(
    compiler::machine::TargetDescription const& description, std::vector<Row> table)
{
    auto target = TableTarget::create(description, std::move(table));
    REQUIRE(target.has_value());
    return std::shared_ptr<compiler::machine::ITarget const> { std::move(*target) };
}

/// x86-64's target for @p description, its f32.lt row taking be (below or equal) for b (below).
[[nodiscard]] std::shared_ptr<compiler::machine::ITarget const> x64InvertedLessThan(
    compiler::machine::TargetDescription const& description)
{
    auto table = std::vector<compiler::x86_64::SelectionRow>(compiler::x86_64::SelectionTable.begin(),
                                                             compiler::x86_64::SelectionTable.end());
    table[std::to_underlying(compiler::x86_64::SelectionRowId::F32Lt)].emitter.condition =
        compiler::x86_64::ConditionCode::BelowOrEqual;
    return tableTargetOf<compiler::x86_64::testing::TableTarget>(description, std::move(table));
}

/// arm64's target for @p description, its f32.lt row taking f32.ge's steps (fcmp, then cset ge: not less, of
/// ordered operands) for its own (cset mi). The condition is the step row's (comparisonConditionOf()), which
/// a branch folding the comparison reads too.
[[nodiscard]] std::shared_ptr<compiler::machine::ITarget const> arm64InvertedLessThan(
    compiler::machine::TargetDescription const& description)
{
    auto table = std::vector<compiler::arm64::SelectionRow>(compiler::arm64::SelectionTable.begin(),
                                                            compiler::arm64::SelectionTable.end());
    table[std::to_underlying(compiler::arm64::SelectionRowId::F32Lt)].emitter.parameter =
        std::to_underlying(compiler::arm64::StepRowId::F32Ge);
    return tableTargetOf<compiler::arm64::testing::TableTarget>(description, std::move(table));
}

/// Per architecture, its target with the f32.lt row planted wrong.
struct PlantedRow
{
    compiler::machine::Architecture architecture; ///< The architecture.
    /// Its target for a description of the architecture.
    std::shared_ptr<compiler::machine::ITarget const> (*create)(
        compiler::machine::TargetDescription const& description);
};

/// Every architecture with a compiled backend, in Architecture order.
constexpr auto PlantedRows = std::to_array<PlantedRow>({
    { .architecture = compiler::machine::Architecture::X64, .create = &x64InvertedLessThan },
    { .architecture = compiler::machine::Architecture::Arm64, .create = &arm64InvertedLessThan },
});

/// A compiled participant of @p mode whose target selects by the host's table with its f32.lt row
/// inverted (PlantedRows): what a selection bug looks like in the lane it is compiled for.
[[nodiscard]] Participant invertedLessThan(runtime::ExecutionMode mode, std::string_view name)
{
    auto const row = std::ranges::find(PlantedRows, HostArchitecture, &PlantedRow::architecture);
    REQUIRE(row != PlantedRows.end());
    return compiledParticipant(mode,
                               row->create(compiler::machine::TargetDescription {
                                   .architecture = row->architecture,
                                   .abi = HostOperatingSystemAbi,
                                   .features = execution::HostCpuFeatureProbe {}.features() }),
                               name);
}

} // namespace

TEST_CASE("Differential.lane1IsExact")
{
    // A NaN's payload is an observable like any other in lane 1, and in lane 2 on a canonicalized module.
    for (auto const& placement: nanPlacements())
    {
        INFO("the NaN of the " << placement.name);
        auto const deterministic = runWithOtherNan(placement, Lane::Deterministic, ModuleNans::Arbitrary);
        CHECK(verdictOf(deterministic) == Verdict::Finding);
        auto const canonical = runWithOtherNan(placement, Lane::Production, ModuleNans::Canonical);
        CHECK(verdictOf(canonical) == Verdict::Finding);
    }
    // Unperturbed, the module agrees exactly in both lanes.
    auto const module = compiled(NanModule);
    for (auto const lane: EveryLane)
    {
        auto const runner =
            DifferentialRunner { { referenceParticipant(), referenceParticipant() }, lane, FuzzLimits, {} };
        CHECK(verdictOf(runner.run(module, seedBytes(1))) == Verdict::Agree);
    }
}

TEST_CASE("Differential.lane2ToleratesOnlyNaNValues")
{
    // Lane 2 on any module: a NaN-valued result or global may carry other bits; the same bits stored to
    // memory are a Finding, as is a NaN where the reference has a number.
    auto const placements = nanPlacements();
    auto const verdictAt = [&](std::string_view name) {
        auto const placement = std::ranges::find(placements, name, &NanPlacement::name);
        REQUIRE(placement != placements.end());
        return runWithOtherNan(*placement, Lane::Production, ModuleNans::Arbitrary);
    };
    CHECK(verdictOf(verdictAt("result")) == Verdict::NanPayload);
    CHECK(verdictOf(verdictAt("global")) == Verdict::NanPayload);
    // The same bits stored to memory are a NaN-valued word in both: what a module of any NaN stores of 0 / 0
    // in Production. Canonicalized, it is a Finding (lane1IsExact).
    CHECK(verdictOf(verdictAt("memory")) == Verdict::NanPayload);
    // The same bits stored by an i32.store are a Finding: they are a NaN's bits, not a NaN (E3).
    auto const integerStore = verdictAt("integer store");
    REQUIRE_FALSE(integerStore.has_value());
    CHECK(integerStore.error().field == "memoryHashes");
    auto const memoryPlacement =
        std::ranges::find(placements, std::string_view { "memory" }, &NanPlacement::name);
    REQUIRE(memoryPlacement != placements.end());
    auto const canonicalStore = runWithOtherNan(*memoryPlacement, Lane::Production, ModuleNans::Canonical);
    REQUIRE_FALSE(canonicalStore.has_value());
    CHECK(canonicalStore.error().field == "memoryHashes");
    // A memory word that is no NaN in one of them is a Finding on any module.
    auto const notNan = perturbed("not-a-nan",
                                  [](runtime::Store& store,
                                     runtime::ICodeExecutor& /*inner*/,
                                     runtime::FuncAddr function,
                                     std::span<runtime::Value> /*results*/,
                                     std::expected<void, runtime::Abrupt>& /*outcome*/) {
                                      auto const bytes =
                                          store.memory(instanceOf(store, function).memories.front()).bytes();
                                      bytes[3] = std::byte { 0x3F };
                                  });
    auto const notNanRunner =
        DifferentialRunner { { referenceParticipant(), notNan }, Lane::Production, FuzzLimits, {} };
    auto const notNanOutcome = notNanRunner.run(compiled(NanModule), seedBytes(1), ModuleNans::Arbitrary);
    REQUIRE_FALSE(notNanOutcome.has_value());
    CHECK(notNanOutcome.error().field == "memoryHashes");
    // The memory rule, word by word: only words a float store of their width wrote last, whole.
    auto const memoryOf = [](std::initializer_list<uint8_t> bytes) {
        auto memory = std::vector<std::byte> {};
        for (auto const byte: bytes)
            memory.push_back(std::byte { byte });
        return std::vector<std::vector<std::byte>> { memory };
    };
    auto const tagsOf = [](std::initializer_list<uint8_t> tags) {
        return FloatWordTags { std::vector<uint8_t>(tags) };
    };
    auto const f32At0 = tagsOf({ 0x40, 0x41, 0x42, 0x43 });
    auto const none = tagsOf({ 0, 0, 0, 0 });
    CHECK(differsOnlyInNanWords(memoryOf({ 0, 0, 0xC0, 0x7F }), memoryOf({ 1, 0, 0xC0, 0x7F }), f32At0));
    CHECK(differsOnlyInNanWords(memoryOf({ 0, 0, 0xC0, 0x7F }), memoryOf({ 0, 0, 0xC0, 0xFF }), f32At0));
    CHECK_FALSE(differsOnlyInNanWords(memoryOf({ 0, 0, 0xC0, 0x7F }), memoryOf({ 1, 0, 0xC0, 0x7F }), none));
    CHECK_FALSE(
        differsOnlyInNanWords(memoryOf({ 0, 0, 0xC0, 0x7F }), memoryOf({ 0, 0, 0xC0, 0x3F }), f32At0));
    // A word an integer store overwrote in part is no float's any more.
    CHECK_FALSE(differsOnlyInNanWords(
        memoryOf({ 0, 0, 0xC0, 0x7F }), memoryOf({ 1, 0, 0xC0, 0x7F }), tagsOf({ 0x40, 0x41, 0, 0x43 })));
    CHECK(differsOnlyInNanWords(memoryOf({ 0, 0, 0, 0, 0, 0, 0xF8, 0x7F }),
                                memoryOf({ 0, 0, 0, 0, 1, 0, 0xF8, 0x7F }),
                                tagsOf({ 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87 })));
    // An unaligned float word is one too.
    CHECK(differsOnlyInNanWords(memoryOf({ 9, 0, 0, 0xC0, 0x7F }),
                                memoryOf({ 9, 1, 0, 0xC0, 0x7F }),
                                tagsOf({ 0, 0x40, 0x41, 0x42, 0x43 })));
    CHECK_FALSE(differsOnlyInNanWords(
        memoryOf({ 0, 0, 0xC0 }), memoryOf({ 1, 0, 0xC0 }), tagsOf({ 0x40, 0x41, 0x42 })));
    CHECK_FALSE(differsOnlyInNanWords(memoryOf({ 0 }), memoryOf({ 0, 0 }), tagsOf({ 0 })));
    // The tags as the reference interpreter's writes leave them: a float store tags its word, any other write
    // clears what it writes, and a copy carries the tags.
    auto stores = FloatStoreWords {};
    stores.written(reference::MemoryRange { .memory = 7, .offset = 0, .bytes = 4 },
                   reference::MemoryWriteKind::Float);
    stores.written(reference::MemoryRange { .memory = 7, .offset = 8, .bytes = 4 },
                   reference::MemoryWriteKind::Float);
    stores.written(reference::MemoryRange { .memory = 7, .offset = 9, .bytes = 1 },
                   reference::MemoryWriteKind::Bytes);
    stores.copied(reference::MemoryRange { .memory = 7, .offset = 4, .bytes = 4 },
                  reference::MemoryRange { .memory = 7, .offset = 0, .bytes = 4 });
    auto const memories = std::array { runtime::MemAddr { 7 } };
    auto const sizes = std::array { std::size_t { 12 } };
    CHECK(stores.tagsOf(memories, sizes)
          == FloatWordTags { { 0x40, 0x41, 0x42, 0x43, 0x40, 0x41, 0x42, 0x43, 0x40, 0, 0x42, 0x43 } });

    auto const numbered = perturbed("number",
                                    [](runtime::Store& /*store*/,
                                       runtime::ICodeExecutor& /*inner*/,
                                       runtime::FuncAddr /*function*/,
                                       std::span<runtime::Value> results,
                                       std::expected<void, runtime::Abrupt>& outcome) {
                                        if (outcome && !results.empty())
                                            results.front() = runtime::F32 { 0x3F80'0000 }; // 1.0
                                    });
    auto const runner =
        DifferentialRunner { { referenceParticipant(), numbered }, Lane::Production, FuzzLimits, {} };
    auto const outcome = runner.run(compiled(NanModule), seedBytes(1), ModuleNans::Arbitrary);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().field == "outcome");

    // The rule is data: lane 2 tolerates NaN values on any module and on none canonicalized, lane 1 on none.
    CHECK(ruleOf(Lane::Production, ModuleNans::Arbitrary) == NanRule::NanValuesTolerated);
    CHECK(ruleOf(Lane::Production, ModuleNans::Canonical) == NanRule::Exact);
    CHECK(ruleOf(Lane::Deterministic, ModuleNans::Arbitrary) == NanRule::Exact);
    CHECK(agreeUpToNanValues(runtime::Value { runtime::F64 { 0x7FF8'0000'0000'0000 } },
                             runtime::Value { runtime::F64 { 0xFFF8'0000'0000'0001 } }));
    CHECK_FALSE(agreeUpToNanValues(runtime::Value { runtime::F32 { numerics::CanonicalNanF32 } },
                                   runtime::Value { runtime::F64 { numerics::CanonicalNanF64 } }));
    CHECK_FALSE(agreeUpToNanValues(runtime::Value { runtime::I32 { numerics::CanonicalNanF32 } },
                                   runtime::Value { runtime::I32 { OtherNan } }));
}

TEST_CASE("Differential.productionOnlyRowBugIsAFinding")
{
    // The planted row is the host's own table's (PlantedRows: x86-64's and arm64's testing::TableTarget).
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    // A NaN-free module (its floats are converted integers) branching on f32.lt, compiled for Production by a
    // table whose f32.lt row is inverted (testing::TableTarget), against the reference in lane 2: exact, so a
    // Finding. No verdict re-runs the module in Deterministic, where lane 1's participant is compiled right
    // and would agree. The same row planted in lane 1's participant is a Finding there.
    auto const module = compiled(R"(
        (module (func (export "less") (param i32 i32) (result i32)
          (block $less
            (br_if $less (f32.lt (f32.convert_i32_s (local.get 0)) (f32.convert_i32_s (local.get 1))))
            (return (i32.const 0)))
          (i32.const 1)))
    )");
    auto const planted = invertedLessThan(runtime::ExecutionMode::Production, "compiled.planted");
    auto const production =
        DifferentialRunner { { referenceParticipant(), planted }, Lane::Production, FuzzLimits, {} };
    auto const outcome = production.run(module, seedBytes(1), ModuleNans::Canonical);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().participant.starts_with("compiled.planted"));
    CHECK(outcome.error().field == "outcome");
    // Lane 1's compiled participant, of the host's own table, agrees on the same module.
    auto const deterministic = DifferentialRunner {
        participantsOf(Engines::Compiled, Lane::Deterministic), Lane::Deterministic, FuzzLimits, {}
    };
    CHECK(verdictOf(deterministic.run(module, seedBytes(1))) == Verdict::Agree);
    // The same row planted in lane 1's participant is a Finding there too.
    auto const plantedDeterministic =
        invertedLessThan(runtime::ExecutionMode::Deterministic, "compiled.planted");
    auto const lane1 = DifferentialRunner {
        { referenceParticipant(), plantedDeterministic }, Lane::Deterministic, FuzzLimits, {}
    };
    auto const lane1Outcome = lane1.run(module, seedBytes(1));
    REQUIRE_FALSE(lane1Outcome.has_value());
    CHECK(lane1Outcome.error().field == "outcome");
}

namespace
{

/// How often the compiled code of the counting participant took a poll's slow path (the PollSlow stub).
std::atomic<uint64_t> slowPolls { 0 };

/// PollSlow, counted: what the counting participant's stores call in its place.
compiler::StubResult countedPollSlow(compiler::ExecutionState* state,
                                     compiler::InstanceContext const* context,
                                     uint64_t site) noexcept
{
    slowPolls.fetch_add(1, std::memory_order_relaxed);
    return execution::pollSlow(state, context, site);
}

/// The stub entries with PollSlow counted.
[[nodiscard]] std::vector<void const*> const& countedStubEntries()
{
    static auto const entries = [] {
        auto const original = execution::stubEntries();
        auto copied = std::vector<void const*>(original.begin(), original.end());
        copied[std::to_underlying(compiler::RuntimeStub::PollSlow)] =
            execution::entryAddress(execution::StubEntry { &countedPollSlow });
        return copied;
    }();
    return entries;
}

/// A compiled executor whose store's code calls countedPollSlow() for every slow path of a poll.
class CountingExecutor final: public runtime::ICodeExecutor
{
  public:
    explicit CountingExecutor(std::unique_ptr<runtime::ICodeExecutor> inner): _inner { std::move(inner) } {}

    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner->engine(); }

    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override
    {
        return _inner->invoke(store, function, args, results);
    }

    void prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept override
    {
        _inner->prepareInstance(store, moduleInstance);
        auto& compiled = static_cast<execution::CompiledExecutor&>(*_inner);
        execution::testing::ExecutorInternals::state(compiled, store).stubs = countedStubEntries().data();
    }

  private:
    std::unique_ptr<runtime::ICodeExecutor> _inner;
};

/// The compiled engine in @p mode, its slow polls counted (slowPolls).
[[nodiscard]] Participant countingCompiled(runtime::ExecutionMode mode)
{
    auto participant = compiledParticipant(mode, execution::HostCpuFeatureProbe {}.features());
    participant.name = "compiled.counted";
    participant.makeExecutor = [make = participant.makeExecutor](runtime::StoreLimits const& limits) {
        return std::make_unique<CountingExecutor>(make(limits));
    };
    return participant;
}

} // namespace

TEST_CASE("Differential.observerFractionKeepsTheFastPath")
{
    // The plan observes a seed-derived one run in eight, per run rather than per call because a store's
    // observer is fixed at its construction. Every run is unobserved too: there the compiled code takes no
    // poll's slow path (the PollSlow stub, counted), so its fast path ran; an observed run takes it at every
    // poll, and only there are polls counted.
    auto const module = compiled(R"(
        (module (func (export "count") (param i32) (result i32) (local i32)
          (loop $again
            (local.set 1 (i32.add (local.get 1) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get 1) (i32.const 10))))
          (local.get 1)))
    )");
    constexpr auto Runs = uint64_t { 64 };
    auto participants = participantsOf(Engines::Interpreters, Lane::Production);
    if (hasCompiledEngine())
        participants = { referenceParticipant(), countingCompiled(runtime::ExecutionMode::Production) };
    auto const runner =
        DifferentialRunner { participants, Lane::Production, FuzzLimits, {}, ObserverPlan {} };
    auto observedRuns = uint64_t { 0 };
    for (auto const run: std::views::iota(uint64_t { 0 }, Runs))
    {
        auto const seed = seedBytes(run);
        slowPolls = 0;
        auto const observations = runner.observe(module, seed);
        REQUIRE(observations.has_value());
        auto const isRunObserved =
            std::ranges::any_of(*observations, [](ParticipantObservation const& observation) {
                return observation.mode == ObservationMode::Observed;
            });
        CHECK(isRunObserved == isObserved(ObserverPlan {}, seed));
        observedRuns += isRunObserved ? 1 : 0;
        auto observedPolls = uint64_t { 0 };
        for (auto const& observation: *observations)
        {
            REQUIRE(observation.observation.has_value());
            auto polls = uint64_t { 0 };
            for (auto const& call: observation.observation->calls)
                for (auto const count: call.polls)
                    polls += count;
            // The observer counts every poll of its run; the fast path's polls reach no observer.
            if (observation.mode == ObservationMode::Observed)
                CHECK(polls > 0);
            else
                CHECK(polls == 0);
            if (observation.mode == ObservationMode::Observed
                && observation.participant == "compiled.counted")
                observedPolls = polls;
        }
        if (hasCompiledEngine())
        {
            // Unobserved, every poll took the fast path; observed, every one the slow path.
            INFO("run " << run << ": " << slowPolls.load() << " slow polls, " << observedPolls
                        << " observed");
            if (isRunObserved)
                CHECK(slowPolls.load() >= observedPolls);
            else
                CHECK(slowPolls.load() == 0);
        }
        CHECK(verdictOf(runner.compare(module, seed, *observations)) == Verdict::Agree);
    }
    // One in eight, give or take what 64 seeds make of it; never all, never none.
    CHECK(observedRuns >= Runs / 32);
    CHECK(observedRuns <= Runs / 4);
    CHECK(isObserved(EveryRunObserved, seedBytes(5)));
    CHECK_FALSE(isObserved(ObserverPlan { .observedOneIn = 0 }, seedBytes(5)));
}

namespace
{

/// Whether this host's compiled engine lowers exception handling (CompilerFeatureTable's lowered column):
/// where it does not yet, the exception corpus's modules are refused as deferred, and nothing is compared.
[[nodiscard]] bool compilesExceptions() noexcept
{
    return hasCompiledEngine() && HostArchitecture.has_value()
           && compiler::moduleFeatures(*HostArchitecture).has(Feature::ExceptionHandling);
}

/// FuzzLimits with ten times its steps: sweepEveryDepth's stacks of every depth take about 34'000 polls a
/// call.
constexpr auto ExceptionCorpusLimits = [] {
    auto limits = FuzzLimits;
    limits.maxSteps = 1'000'000;
    return limits;
}();

/// One module of the exception corpus, and the limits it runs with.
struct ExceptionCorpusModule
{
    std::filesystem::path path;  ///< The module, as text or binary.
    runtime::StoreLimits limits; ///< Its store's limits.
};

/// The exception corpus: the edge module of exceptions (with the edges' limits, as agreesOnTheEdges runs it),
/// the hand-written exception modules (tests/differential/exceptions/), then every binary of the spec's
/// exception scripts the harness compares.
[[nodiscard]] std::vector<ExceptionCorpusModule> exceptionCorpus()
{
    auto const root = sourceDirectory() / "tests";
    auto corpus =
        std::vector<ExceptionCorpusModule> { { .path = root / "differential" / "edges" / "exceptions.wat",
                                               .limits = EdgeLimits } };
    auto written = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { root / "differential" / "exceptions" })
        if (entry.path().extension() == ".wat")
            written.push_back(entry.path());
    auto spec = std::vector<std::filesystem::path> {};
    for (auto const& entry:
         std::filesystem::recursive_directory_iterator { root / "spec" / "wasm3" / "core" / "exceptions" })
        if (entry.is_regular_file() && entry.path().extension() == ".wasm")
            spec.push_back(entry.path());
    std::ranges::sort(written);
    std::ranges::sort(spec);
    for (auto const& path: written)
        corpus.push_back({ .path = path, .limits = ExceptionCorpusLimits });
    for (auto const& path: spec)
        corpus.push_back({ .path = path, .limits = FuzzLimits });
    return corpus;
}

} // namespace

TEST_CASE("Differential.exceptionCorpusAgrees")
{
    // The exception corpus on the reference and the compiled engine in each lane, each run with a seed of
    // its own and the fuzzers' observer fraction (one run in eight observed): every run compares the steps,
    // which a collection's polls charge, the collections and the observed runs' every poll site's count,
    // Collection and Unwind among them, so a stack map whose items differ from the reference's root set by
    // one changes what is compared. The observed runs must have collected and unwound, or the comparison
    // proved nothing.
    if (!compilesExceptions())
        SKIP("this host's compiled engine does not lower exception handling yet");
    constexpr auto Seeds = uint64_t { 8 };
    auto compared = std::size_t { 0 };
    auto observedRuns = std::size_t { 0 };
    auto reach = Reach {};
    for (auto const& [path, limits]: exceptionCorpus())
    {
        auto const module = readModule(path);
        REQUIRE(module.has_value());
        if (!loadForComparison(*module))
            continue;
        ++compared;
        for (auto const lane: EveryLane)
        {
            auto const runner = DifferentialRunner {
                participantsOf(Engines::Compiled, lane), lane, limits, {}, ObserverPlan {}
            };
            for (auto const seed: std::views::iota(uint64_t { 0 }, Seeds))
            {
                auto const bytes = seedBytes(seed);
                auto const observations = runner.observe(*module, bytes);
                REQUIRE(observations.has_value());
                auto const outcome = runner.compare(*module, bytes, *observations);
                auto const what =
                    std::format("{} seed {} lane {}", path.string(), seed, std::to_underlying(lane));
                requireNoFinding(outcome, what);
                INFO(what);
                CHECK(verdictOf(outcome) != Verdict::Inconclusive);
                for (auto const& observation: *observations)
                    if (observation.mode == ObservationMode::Observed
                        && observation.participant == "reference" && observation.observation)
                    {
                        ++observedRuns;
                        reach.add(*observation.observation);
                    }
            }
        }
    }
    INFO(describe(reach));
    CHECK(compared >= 10);
    CHECK(observedRuns > 0);
    CHECK(reach.collections > 0);
    CHECK(reach.unwinds > 0);
    CHECK(reach.thrown > 0);
}

TEST_CASE("Differential.exceptionLimitAtTheSameThrow")
{
    // limit.wat holds one exception live in each of every k frames of a recursion of 900 until the store's 64
    // fill the arena: the throw past them sweeps, finds every one live through the frames' stack maps, and
    // traps ExceptionLimitExceeded. The compiled engine traps at the same throw as the reference (the global
    // counting throws begun, compared after the call), with the same steps and polls, in both lanes; a frame
    // holding fewer than 64 never trips it.
    if (!compilesExceptions())
        SKIP("this host's compiled engine does not lower exception handling yet");
    auto const module = readModule(sourceDirectory() / "tests" / "differential" / "exceptions" / "limit.wat");
    REQUIRE(module.has_value());
    auto const bytes = seedBytes(1);
    for (auto const lane: EveryLane)
    {
        INFO("lane " << std::to_underlying(lane));
        auto const runner =
            DifferentialRunner { participantsOf(Engines::Compiled, lane), lane, FuzzLimits, {} };
        auto const observations = runner.observe(*module, bytes);
        REQUIRE(observations.has_value());
        requireNoFinding(runner.compare(*module, bytes, *observations), "limit.wat");
        // What the reference did: the exports holding every 1st, 3rd and 7th exception trap at the limit
        // (holdEvery1 at its 65th throw), every 20th's 45 never do.
        auto const reference =
            std::ranges::find_if(*observations, [](ParticipantObservation const& observation) {
                return observation.participant == "reference"
                       && observation.mode == ObservationMode::Observed;
            });
        REQUIRE(reference != observations->end());
        REQUIRE(reference->observation.has_value());
        auto const limitTrapped = [](Observation const& call) {
            auto const* abrupt = std::get_if<runtime::Abrupt>(&call.outcome);
            auto const* trap = abrupt != nullptr ? std::get_if<runtime::Trap>(abrupt) : nullptr;
            return trap != nullptr && trap->code == runtime::TrapCode::ExceptionLimitExceeded;
        };
        auto trips = std::vector<std::string> {};
        for (auto const& call: reference->observation->calls)
            if (limitTrapped(call))
                trips.push_back(call.exportName);
        INFO("trapped at the limit: " << trips.size());
        CHECK(std::ranges::count(trips, std::string { "holdEvery1" }) == DifferentialRunner::CallRounds);
        CHECK(std::ranges::count(trips, std::string { "holdEvery7" }) == DifferentialRunner::CallRounds);
        CHECK(std::ranges::count(trips, std::string { "holdEvery20" }) == 0);
        auto const first = std::ranges::find(
            reference->observation->calls, std::string { "holdEvery1" }, &Observation::exportName);
        REQUIRE(first != reference->observation->calls.end());
        REQUIRE(first->globals.size() == 1);
        CHECK(first->globals.front() == runtime::Value { runtime::I32 { 65 } });
    }
}

namespace
{

/// One tier the SIMD corpus compiles the compiled engine's code for (P5b Decisions D14 and D27): the CPU
/// features its code may use, within the host's, and, where lane 2 runs at the tier, the relaxed SIMD choices
/// its Production rows record, which lane 2's reference computes.
struct SimdCorpusTier
{
    std::string_view name;                        ///< The tier, as a failure names it.
    compiler::machine::Architecture architecture; ///< The target whose tier it is.
    /// What the probe is masked to, each feature of the tiers below it included; none: the host's full
    /// features.
    std::optional<compiler::machine::CpuFeatures> features;
    std::optional<numerics::RelaxedChoicePolicy>
        productionChoices; ///< Lane 2's reference; none: lane 1 only.
};

/// Every tier the SIMD corpus runs at, per target: arm64 at its full features, in both lanes, lane 2 at
/// Arm64RelaxedChoiceTable's choices, then each of x86-64's SimdTierTable rows, in both lanes, lane 2 at the
/// choices its Production rows make at the tier (x64RelaxedPolicy()).
inline constexpr auto SimdCorpusTiers = [] {
    auto tiers = std::array<SimdCorpusTier, 1 + compiler::x86_64::SimdTierTable.size()> {};
    tiers.front() = SimdCorpusTier { .name = "arm64",
                                     .architecture = compiler::machine::Architecture::Arm64,
                                     .features = std::nullopt,
                                     .productionChoices = compiler::arm64::arm64RelaxedPolicy() };
    for (auto&& [tier, row]: std::views::zip(tiers | std::views::drop(1), compiler::x86_64::SimdTierTable))
        tier = SimdCorpusTier { .name = row.name,
                                .architecture = compiler::machine::Architecture::X64,
                                .features = row.features,
                                .productionChoices = compiler::x86_64::x64RelaxedPolicy(row.features) };
    return tiers;
}();

static_assert(std::ranges::all_of(SimdCorpusTiers,
                                  [](SimdCorpusTier const& tier) {
                                      return !tier.features
                                             || compiler::machine::extendsOnly(*tier.features,
                                                                               tier.architecture);
                                  }),
              "SimdCorpusTiers: every tier's features must extend its own target");

/// The hand-written SIMD modules (tests/differential/simd/), in name order.
[[nodiscard]] std::vector<std::filesystem::path> simdCorpus()
{
    auto corpus = std::vector<std::filesystem::path> {};
    for (auto const& entry:
         std::filesystem::directory_iterator { sourceDirectory() / "tests" / "differential" / "simd" })
        if (entry.path().extension() == ".wat")
            corpus.push_back(entry.path());
    std::ranges::sort(corpus);
    return corpus;
}

/// The features @p tier compiles for: the host's, masked to the tier's; or, where the host lacks some of
/// them, the ones it lacks named (P5b Decision D27: such a tier is skipped).
[[nodiscard]] std::expected<compiler::machine::CpuFeatures, std::string> hostFeaturesFor(
    SimdCorpusTier const& tier)
{
    auto const host = execution::HostCpuFeatureProbe {}.features();
    if (!tier.features)
        return host;
    auto const missing = tier.features->without(host);
    if (missing == compiler::machine::CpuFeatures {})
        return *tier.features;
    auto names = std::string {};
    for (auto const& row: compiler::machine::CpuFeatureTable)
        if (missing.contains(row.feature))
            names += std::format("{}{}", names.empty() ? "" : ", ", row.name);
    return std::unexpected { std::format("this host lacks {}", names) };
}

/// Runs @p module at @p seed with the reference computing @p choices and the compiled engine's code for
/// @p features, held to them (Participant::relaxed) rather than to its target's recorded choices, in @p lane,
/// on any argument floats (RelaxedOperands::Any's operands).
[[nodiscard]] std::expected<Verdict, Divergence> runSimdTier(std::span<std::byte const> module,
                                                             uint64_t seed,
                                                             Lane lane,
                                                             compiler::machine::CpuFeatures features,
                                                             numerics::RelaxedChoicePolicy const& choices)
{
    auto const bytes = seedBytes(seed);
    auto participants = std::vector<Participant> { referenceParticipant(choices) };
    participants.push_back(compiledParticipant(modeOf(lane), features));
    participants.back().relaxed = choices;
    auto const runner = DifferentialRunner {
        std::move(participants), lane, FuzzLimits, interruptionFor(bytes), EveryRunObserved,
        ArgumentFloats::Any
    };
    return runner.run(module, bytes);
}

} // namespace

TEST_CASE("Differential.simdCorpusAgrees")
{
    // The SIMD corpus (tests/differential/simd/: integer, float, lanes and memory, shuffles, relaxed) at
    // every tier of this host's target (SimdCorpusTiers), on any argument bits: lane 1 against the reference
    // at the text's deterministic profile, and lane 2, where the tier names its choices, against the
    // reference at the choice each Production row records (P5b Decision D14), compared exactly. Float results
    // are canonicalized in the modules, as NanPolicy::Canonicalize's are. Where a tier's choices are not the
    // profile's, the reference at the profile must diverge from the tier's lane 2 on the relaxed module: the
    // corpus tells the choices apart, so a row whose recorded choice is wrong is found.
    if (!hasCompiledEngine() || !HostArchitecture.has_value())
        SKIP("this host runs no compiled code");
    constexpr auto Seeds = uint64_t { 8 };
    auto const corpus = simdCorpus();
    REQUIRE(corpus.size() >= 5);
    auto tiersRun = std::size_t { 0 };
    auto skipped = std::vector<std::string> {};
    for (auto const& tier: SimdCorpusTiers)
    {
        if (tier.architecture != *HostArchitecture)
            continue;
        auto const features = hostFeaturesFor(tier);
        if (!features)
        {
            skipped.push_back(std::format("{}: {}", tier.name, features.error()));
            continue;
        }
        ++tiersRun;
        for (auto const& path: corpus)
        {
            auto const module = readModule(path);
            if (!module)
                UNSCOPED_INFO(path.string() << ": " << module.error());
            REQUIRE(module.has_value());
            REQUIRE(loadForComparison(*module).has_value());
            for (auto const seed: std::views::iota(uint64_t { 0 }, Seeds))
            {
                auto const what = std::format("{} at {} seed {}", path.filename().string(), tier.name, seed);
                auto const deterministic = runSimdTier(*module,
                                                       seed,
                                                       Lane::Deterministic,
                                                       *features,
                                                       numerics::RelaxedChoicePolicy::deterministic());
                requireNoFinding(deterministic, what + " lane 1");
                INFO(what);
                CHECK(verdictOf(deterministic) != Verdict::Inconclusive);
                if (!tier.productionChoices)
                    continue;
                auto const production =
                    runSimdTier(*module, seed, Lane::Production, *features, *tier.productionChoices);
                requireNoFinding(production, what + " lane 2");
                CHECK(verdictOf(production) != Verdict::Inconclusive);
            }
        }
        if (!tier.productionChoices
            || *tier.productionChoices == numerics::RelaxedChoicePolicy::deterministic())
            continue;
        // The reference at the profile, not the tier's choices: lane 2 finds the difference.
        auto const relaxed =
            readModule(sourceDirectory() / "tests" / "differential" / "simd" / "relaxed.wat");
        REQUIRE(relaxed.has_value());
        auto found = false;
        for (auto const seed: std::views::iota(uint64_t { 0 }, Seeds))
            found = found
                    || !runSimdTier(*relaxed,
                                    seed,
                                    Lane::Production,
                                    *features,
                                    numerics::RelaxedChoicePolicy::deterministic())
                            .has_value();
        INFO(tier.name << ": lane 2 at the profile's choices");
        CHECK(found);
    }
    for (auto const& reason: skipped)
        UNSCOPED_INFO("SKIP " << reason);
    std::println("{} tier(s) run, {} skipped", tiersRun, skipped.size());
    CHECK(tiersRun > 0);
}

namespace
{

/// Every module a divergence of the compiled engine was found in, on the reference, the fast interpreter
/// and the compiled engine, in both lanes, each by its recorded policy (<seed>.policy): as
/// CorpusReplay.everyRegressionAgrees, but naming each participant.
void requireRegressionsAgree()
{
    auto const modules = regressionModules(sourceDirectory() / "tests" / "differential" / "regressions");
    if (!modules)
        UNSCOPED_INFO(modules.error());
    REQUIRE(modules.has_value());
    REQUIRE_FALSE(modules->empty());
    for (auto const& entry: *modules)
    {
        auto const& path = entry.path;
        auto const seed = entry.seed;
        auto const nans = entry.nans;
        auto const module = readModule(path);
        REQUIRE(module.has_value());
        auto const bytes = seedBytes(seed);
        for (auto const lane: EveryLane)
        {
            auto const participants = everyEngine(lane);
            CHECK(participants.size() >= (hasCompiledEngine() ? 3U : 2U));
            auto const runner = DifferentialRunner { participants, lane, FuzzLimits, interruptionFor(bytes) };
            auto const outcome = runner.run(*module, bytes, nans);
            requireNoFinding(outcome, path.string());
            // A regression module the compiled engine refuses, or one not compared, no longer tests it.
            INFO(path.string());
            CHECK(verdictOf(outcome) != Verdict::Inconclusive);
        }
    }
}

} // namespace

TEST_CASE("Differential.regressionCorpusAgrees")
{
    requireRegressionsAgree();
}

TEST_CASE("Differential.regressionCorpusAgreesOnArm64")
{
    // The regression corpus on an arm64 host, where every module a divergence was found in meets arm64's
    // compiled code beside both interpreters in both lanes: as Differential.regressionCorpusAgrees, which
    // skips nothing, but required to have the compiled participant.
    if (HostArchitecture != compiler::machine::Architecture::Arm64
        || HostFloatEnvironmentPinning != runtime::FloatEnvironmentPinning::Pinned)
        SKIP("not an arm64 host whose float row pins the control register");
    REQUIRE(hasCompiledEngine());
    requireRegressionsAgree();
}

TEST_CASE("Differential.regressionCorpusAgreesInGuardMode", "[guardpages]")
{
    // The regressions on every engine and on the compiled engine on guard pages on each published layout, in
    // both lanes, each by its recorded policy: a divergence found with explicit checks stays fixed with guard
    // pages too.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    isoline::execution::testing::requireGuardPageCode();
    auto const modules = regressionModules(sourceDirectory() / "tests" / "differential" / "regressions");
    if (!modules)
        UNSCOPED_INFO(modules.error());
    REQUIRE(modules.has_value());
    REQUIRE_FALSE(modules->empty());
    for (auto const& entry: *modules)
    {
        auto const& path = entry.path;
        auto const seed = entry.seed;
        auto const nans = entry.nans;
        auto const module = readModule(path);
        REQUIRE(module.has_value());
        auto const bytes = seedBytes(seed);
        for (auto const lane: EveryLane)
        {
            auto const participants = everyEngineWithGuardPages(lane);
            CHECK(participants.size() == everyEngine(lane).size() + runtime::MemoryLayoutTable.size());
            auto const runner = DifferentialRunner { participants, lane, FuzzLimits, interruptionFor(bytes) };
            requireNoFinding(runner.run(*module, bytes, nans), path.string());
        }
    }
}

TEST_CASE("Differential.guardParticipantsRelyOnTheirLayout", "[guardpages]")
{
    // Each guard-page participant is named by its mode and layout, compiles guard-page code relying on the
    // harness's layout of its row, with which its stores reserve their memories; the explicit participants
    // compile explicit checks and keep their memories on the heap.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    isoline::execution::testing::requireGuardPageCode();
    auto const validated = loadForComparison(compiled(R"((module
  (memory 1)
  (func (export "load") (param i32) (result i32) (i32.load (local.get 0)))))"));
    REQUIRE(validated.has_value());
    auto const boundsOf = [&](Participant const& participant, Lane lane) {
        auto const lowered = participant.lowerModule(*validated, modeOf(lane));
        REQUIRE(lowered.has_value());
        auto const* code = dynamic_cast<execution::CompiledModuleCode const*>(lowered->get());
        REQUIRE(code != nullptr);
        return std::tuple { code->compiled().config.boundsMode,
                            code->compiled().config.layout,
                            code->compiled().faultSites.size() };
    };
    for (auto const lane: EveryLane)
    {
        auto const participants = everyEngineWithGuardPages(lane);
        auto const explicitCount = everyEngine(lane).size();
        REQUIRE(participants.size() == explicitCount + runtime::MemoryLayoutTable.size());
        for (auto const& participant: std::span { participants }.first(explicitCount))
            CHECK_FALSE(participant.guardPageLayout.has_value());
        for (auto const [index, layout]: core::views::enumerate(runtime::MemoryLayoutTable))
        {
            auto const& participant = participants[explicitCount + index];
            INFO(participant.name);
            CHECK(participant.name
                  == std::format("compiled.{}.guard.{}",
                                 modeOf(lane) == runtime::ExecutionMode::Deterministic ? "deterministic"
                                                                                       : "production",
                                 layout.name));
            CHECK(participant.guardPageLayout == harnessLayoutOf(layout.row));
            CHECK(participant.dispatchRows == runtime::DispatchRows::Kept);
            auto const [bounds, codeLayout, faultSites] = boundsOf(participant, lane);
            CHECK(bounds == compiler::BoundsMode::GuardPages);
            CHECK(codeLayout == harnessLayoutOf(layout.row));
            CHECK(faultSites > 0);
        }
        auto const explicitParticipants = std::span { participants }.first(explicitCount);
        auto const explicitCompiled =
            std::ranges::find_if(explicitParticipants, [](Participant const& participant) {
                return participant.name.starts_with("compiled.");
            });
        REQUIRE(explicitCompiled != explicitParticipants.end());
        auto const [bounds, codeLayout, faultSites] = boundsOf(*explicitCompiled, lane);
        CHECK(bounds == compiler::BoundsMode::Explicit);
        CHECK(codeLayout == runtime::MemoryLayout {});
        CHECK(faultSites == 0);
    }
    // The capped layout reserves FuzzLimits' memory cap; Wasmtime parity its fixed 4 GiB.
    CHECK(harnessLayoutOf(runtime::LayoutRow::Capped).reservationBytes == FuzzLimits.maxMemoryBytes);
    CHECK(harnessLayoutOf(runtime::LayoutRow::WasmtimeParity).reservationBytes == uint64_t { 4 } << 30);
    // The handler is the process's one: installed while held, shared by every caller, so that no other
    // installs beside it.
    auto const handler = harnessFaultHandler();
    CHECK(harnessFaultHandler() == handler);
    auto const second = execution::FaultHandler::install(execution::FaultHandlerConfig {},
                                                         platform::systemFaultInterception());
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == execution::FaultHandlerError::AlreadyInstalled);
}

/// A memory grown near FuzzLimits' cap, the Capped layout's reservation, and then to it, each access at an
/// edge computed from memory.size: the last word, a store straddling the end, the first byte past it, an
/// index wrapped from an i64 whose upper word is not zero, and an access past the reservation itself.
constexpr auto GrownEdgesModule = std::string_view { R"(
(module
  (memory 1 1024)
  (func $end (result i32) (i32.shl (memory.size) (i32.const 16)))
  (func (export "growNearTheCap") (result i32) (memory.grow (i32.sub (i32.const 1023) (memory.size))))
  (func (export "lastWord") (result i32) (i32.load (i32.sub (call $end) (i32.const 4))))
  (func (export "straddlingStore") (i32.store (i32.sub (call $end) (i32.const 2)) (i32.const -1)))
  (func (export "pastTheEnd") (result i32) (i32.load8_u (call $end)))
  (func (export "wrappedLastWord") (result i32)
    (i32.load (i32.wrap_i64 (i64.or (i64.sub (i64.extend_i32_u (call $end)) (i64.const 4))
                                    (i64.const 0x700000000)))))
  (func (export "growToTheCap") (result i32) (memory.grow (i32.sub (i32.const 1024) (memory.size))))
  (func (export "lastByteAtTheCap") (result i32) (i32.load8_u (i32.sub (call $end) (i32.const 1))))
  (func (export "pastTheCap") (result i32) (i32.load offset=4 (i32.sub (call $end) (i32.const 4))))
  (func (export "growPastTheCap") (result i32) (memory.grow (i32.const 1)))
))" };

TEST_CASE("Differential.guardEdgesOfAGrownMemoryAgree", "[guardpages]")
{
    // The ends of a memory grown near the Capped reservation and to it, on guard pages on each published
    // layout, against the reference and explicit checks, in both lanes: each access the explicit code checks
    // and guard-page code leaves to its fault traps alike, and each layout's code faults.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    isoline::execution::testing::requireGuardPageCode();
    REQUIRE(harnessLayoutOf(runtime::LayoutRow::Capped).reservationBytes == uint64_t { 1'024 } << 16);
    auto const module = compiled(GrownEdgesModule);
    auto const features = execution::HostCpuFeatureProbe {}.features();
    for (auto const lane: EveryLane)
    {
        INFO(nameOf(lane));
        auto participants =
            std::vector { referenceParticipant(), compiledParticipant(modeOf(lane), features) };
        auto faults = std::vector<std::shared_ptr<std::atomic<uint64_t>>> {};
        for (auto const& layout: runtime::MemoryLayoutTable)
        {
            faults.push_back(std::make_shared<std::atomic<uint64_t>>(0));
            participants.push_back(countingConvertedFaults(
                compiledGuardParticipant(modeOf(lane), features, layout.row), faults.back()));
        }
        auto const runner = DifferentialRunner { participants, lane, FuzzLimits, {} };
        auto const observations = runner.observe(module, seedBytes(1));
        REQUIRE(observations.has_value());
        requireNoFinding(runner.compare(module, seedBytes(1), *observations), "grown edges");
        auto const& reference = observations->front().observation;
        REQUIRE(reference.has_value());
        auto const trapped = std::ranges::count_if(reference->calls, [](Observation const& call) {
            auto const* abrupt = std::get_if<runtime::Abrupt>(&call.outcome);
            return abrupt != nullptr && std::holds_alternative<runtime::Trap>(*abrupt);
        });
        // pastTheEnd, straddlingStore and pastTheCap in each round, both rounds.
        CHECK(trapped == 6);
        for (auto const [index, layout]: core::views::enumerate(runtime::MemoryLayoutTable))
        {
            INFO(layout.name);
            CHECK(faults[index]->load() > 0);
        }
    }
}

TEST_CASE("Differential.typedCallsAgreeOnEverySignature")
{
    // Functions of random signatures, from no parameter to more than any convention passes in registers, each
    // giving one parameter back or all of them reversed, called by their typed entries: every argument and
    // result crosses where the checked path's do. Most go through the lane, all of them after the first.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    constexpr auto Types = std::to_array<std::string_view>({ "i32", "i64", "f32", "f64", "v128" });
    constexpr auto Functions = std::size_t { 60 };
    constexpr auto MostParameters = std::size_t { 34 };
    auto const typedCalls = std::make_shared<std::atomic<uint64_t>>(0);
    for (auto const seed: std::views::iota(uint32_t { 1 }, uint32_t { 9 }))
    {
        CAPTURE(seed);
        auto random = std::minstd_rand { seed };
        auto text = std::string { "(module" };
        for (auto const function: std::views::iota(std::size_t { 0 }, Functions))
        {
            auto parameters = std::vector<std::string_view> {};
            for ([[maybe_unused]] auto const index:
                 std::views::iota(std::size_t { 0 }, random() % MostParameters))
                parameters.push_back(Types[random() % Types.size()]);
            text += std::format("\n (func (export \"f{}\") (param", function);
            for (auto const type: parameters)
                text += std::format(" {}", type);
            text += ") (result";
            auto returned = std::vector<std::size_t> {};
            if (!parameters.empty() && random() % 4 != 0)
                returned.push_back(random() % parameters.size());
            else
                for (auto const index:
                     std::views::iota(std::size_t { 0 }, parameters.size()) | std::views::reverse)
                    returned.push_back(index);
            for (auto const index: returned)
                text += std::format(" {}", parameters[index]);
            text += ")";
            for (auto const index: returned)
                text += std::format(" local.get {}", index);
            text += ")";
        }
        text += ")";
        for (auto const lane: EveryLane)
        {
            INFO(nameOf(lane));
            auto const runner = DifferentialRunner {
                { referenceParticipant(),
                  typedParticipant(modeOf(lane), execution::HostCpuFeatureProbe {}.features(), typedCalls) },
                lane,
                FuzzLimits,
                {}
            };
            requireNoFinding(runner.run(compiled(text), seedBytes(seed)), "typed signatures");
        }
    }
    if (hasTypedInvocation())
        CHECK(typedCalls->load() > uint64_t { 8 } * 2 * Functions * DifferentialRunner::CallRounds * 9 / 10);
    else
        CHECK(typedCalls->load() == 0);
}

TEST_CASE("Differential.hasTheCompiledEngineOnX64")
{
    // Every x86-64 host runs compiled code, so its runs have a compiled participant in each lane.
    if (HostArchitecture != compiler::machine::Architecture::X64)
        SKIP("not an x86-64 host");
    CHECK(hasCompiledEngine());
    for (auto const lane: EveryLane)
    {
        auto const participants = everyEngine(lane);
        CHECK(std::ranges::any_of(participants, [](Participant const& participant) {
            return participant.name.starts_with("compiled.");
        }));
    }
}

TEST_CASE("Differential.aModuleNotComparedIsInconclusive")
{
    // Bytes that are no module are compared by no participant: nothing agreed.
    auto const runner =
        DifferentialRunner { { referenceParticipant() }, Lane::Deterministic, FuzzLimits, {} };
    auto const notAModule = std::to_array<std::byte>({ std::byte { 0x00 }, std::byte { 0x61 } });
    auto const outcome = runner.run(notAModule, seedBytes(1));
    REQUIRE(outcome.has_value());
    CHECK(*outcome == Verdict::Inconclusive);
}

TEST_CASE("Differential.refusesOnlyDeferredFeaturesAsInconclusive")
{
    // An UnsupportedFeature of a feature the compiler defers on the target compiled for is Inconclusive; of
    // one it says that target compiles, or any other error, a refusal: a Finding. A feature staged on one
    // target alone (#175) is deferred on the other only.
    using compiler::CompileError;
    using compiler::CompileErrorCode;
    using compiler::machine::Architecture;
    for (auto const target: { Architecture::X64, Architecture::Arm64 })
    {
        CAPTURE(static_cast<int>(target));
        // SIMD and relaxed SIMD, staged and lowered by both targets since P5b Task 23: a finding on either.
        for (auto const feature: { Feature::Simd, Feature::RelaxedSimd })
            CHECK(refusalOf(CompileError { .code = CompileErrorCode::UnsupportedFeature, .feature = feature },
                            target)
                  == (compiler::refusesModules(feature, target) ? LoweringRefusal::DeferredFeature
                                                                : LoweringRefusal::Refused));
        CHECK(refusalOf(CompileError { .code = CompileErrorCode::UnsupportedFeature,
                                       .feature = Feature::MultiValue },
                        target)
              == LoweringRefusal::Refused);
        CHECK(refusalOf(CompileError { .code = CompileErrorCode::UnsupportedFeature }, target)
              == LoweringRefusal::Refused);
        CHECK(refusalOf(CompileError { .code = CompileErrorCode::FrameTooLarge }, target)
              == LoweringRefusal::Refused);
        auto const tailCall =
            CompileError { .code = CompileErrorCode::UnsupportedFeature, .feature = Feature::TailCall };
        CHECK(refusalOf(tailCall, target)
              == (compiler::refusesModules(Feature::TailCall, target) ? LoweringRefusal::DeferredFeature
                                                                      : LoweringRefusal::Refused));
    }
    // Tail calls are lowered on both targets since P5b Tasks 6 (x86-64) and 7 (arm64): a refusal of them is a
    // finding on either.
    auto const tailCall =
        CompileError { .code = CompileErrorCode::UnsupportedFeature, .feature = Feature::TailCall };
    CHECK(refusalOf(tailCall, Architecture::X64) == LoweringRefusal::Refused);
    CHECK(refusalOf(tailCall, Architecture::Arm64) == LoweringRefusal::Refused);
}

TEST_CASE("Comparison.vectorNanLanesOnlyAreNanPayload")
{
    // Lane 2 on a v128 result or global (D21, amended 2026-12-09): a difference is NanPayload only when,
    // under the f32x4 or the f64x2 view, every lane that differs is a NaN on both sides and a canonical one
    // (of either sign) in the reference's: a NaN the reference made, which a production lowering leaves as
    // the CPU made it. A difference in any other bits, a NaN on one side alone, or one in integer lanes that
    // only read as NaNs, is a Finding; and lane 1, and lane 2 on a canonicalized module, compare every bit.
    auto const vector = [](uint64_t low, uint64_t high) {
        return runtime::Value { runtime::V128 { .lanes = { low, high } } };
    };
    auto const observedResult = [](runtime::Value const& value) {
        auto call = Observation {};
        call.exportName = "f";
        call.outcome = std::vector { value };
        auto observation = ModuleObservation {};
        observation.calls.push_back(std::move(call));
        return observation;
    };
    auto const observedGlobal = [](runtime::Value const& value) {
        auto observation = ModuleObservation {};
        observation.instantiated.globals.push_back(value);
        return observation;
    };
    // Lane 0 a canonical f32 NaN, lane 1 1.0f, lanes 2 and 3 a canonical f64 NaN's halves.
    auto const nans = vector(0x3F80'0000'7FC0'0000, 0x7FF8'0000'0000'0000);
    struct Row
    {
        std::string_view what;
        runtime::Value expected; ///< The reference's.
        runtime::Value actual;
        Verdict lane2;
    };
    auto const rows = std::to_array<Row>({
        // f32x4: lane 0 another NaN, of the other sign and a payload; the rest equal.
        { .what = "an f32 NaN lane's payload",
          .expected = nans,
          .actual = vector(0x3F80'0000'FFC0'0001, 0x7FF8'0000'0000'0000),
          .lane2 = Verdict::NanPayload },
        // The expected NaN canonical but negative: either sign is canonical.
        { .what = "a negative canonical NaN's lane",
          .expected = vector(0x3F80'0000'FFC0'0000, 0),
          .actual = vector(0x3F80'0000'7FC0'0001, 0),
          .lane2 = Verdict::NanPayload },
        // f64x2: the high lane another f64 NaN, whose low half is no f32 NaN.
        { .what = "an f64 NaN lane's payload",
          .expected = nans,
          .actual = vector(0x3F80'0000'7FC0'0000, 0xFFF8'0000'0000'0001),
          .lane2 = Verdict::NanPayload },
        // Lane 1, 1.0f, is 2.0f: an f32 lane that is no NaN.
        { .what = "a number lane",
          .expected = nans,
          .actual = vector(0x4000'0000'7FC0'0000, 0x7FF8'0000'0000'0000),
          .lane2 = Verdict::Finding },
        // An integer's bits: lane 0 changes in its low byte to a non-NaN pattern.
        { .what = "integer bits",
          .expected = nans,
          .actual = vector(0x3F80'0000'0000'0001, 0x7FF8'0000'0000'0000),
          .lane2 = Verdict::Finding },
        // Lane 0 a NaN in both and lane 1 a number that differs: not every differing lane is a NaN.
        { .what = "a NaN lane beside a number lane",
          .expected = nans,
          .actual = vector(0x4000'0000'FFC0'0000, 0x7FF8'0000'0000'0000),
          .lane2 = Verdict::Finding },
        // i32x4 lanes -1 and -2 are f32 NaNs on both sides, but the reference's is not canonical: it is an
        // integer, which every engine computes exactly.
        { .what = "i32x4 -1 against -2",
          .expected = vector(0xFFFF'FFFF'FFFF'FFFF, 0xFFFF'FFFF'FFFF'FFFF),
          .actual = vector(0xFFFF'FFFF'FFFF'FFFE, 0xFFFF'FFFF'FFFF'FFFF),
          .lane2 = Verdict::Finding },
        // i16x8: lane 0 is wrong (1 against 2), and lane 1 above it is -128 (0xFF80), so the f32 lane they
        // make is a NaN on both sides, a non-canonical one.
        { .what = "an i16x8 lane under a high half of -128",
          .expected = vector(0xFF80'0001, 0),
          .actual = vector(0xFF80'0002, 0),
          .lane2 = Verdict::Finding },
    });
    for (auto const& row: rows)
    {
        INFO(row.what);
        for (auto const& [expectedObservation, actualObservation]:
             { std::pair { observedResult(row.expected), observedResult(row.actual) },
               std::pair { observedGlobal(row.expected), observedGlobal(row.actual) } })
        {
            auto const lane2 =
                compare(expectedObservation, actualObservation, NanRule::NanValuesTolerated, RootRule::Exact);
            CHECK((lane2.has_value() ? *lane2 : Verdict::Finding) == row.lane2);
            CHECK_FALSE(
                compare(expectedObservation, actualObservation, NanRule::Exact, RootRule::Exact).has_value());
        }
        CHECK(agreeUpToNanValues(row.expected, row.actual) == (row.lane2 == Verdict::NanPayload));
    }
    CHECK(compare(observedResult(nans), observedResult(nans), NanRule::Exact, RootRule::Exact)
          == Verdict::Agree);
}

TEST_CASE("Differential.typedAndGenericImportsAgree")
{
    // The recording host makes the fuzz modules' imports typed for a module whose types and functions number
    // an even count, generic otherwise (docs/design/typed-host-functions.md): both forms agree with the
    // reference on every engine, the host's re-entries and writes included. The second module's extra type
    // flips the form, so that one of the two is each.
    auto const first = compiled(R"((module
        (import "env" "host" (func $host (param i32 i64) (result i32)))
        (import "env" "reenter" (func $reenter (param i32) (result i32)))
        (memory 1)
        (func (export "f") (param i32) (result i32)
            (i32.add (call $host (local.get 0) (i64.const 7)) (call $reenter (local.get 0))))))");
    auto const second = compiled(R"((module
        (type (func (param f64)))
        (import "env" "host" (func $host (param i32 i64) (result i32)))
        (import "env" "reenter" (func $reenter (param i32) (result i32)))
        (memory 1)
        (func (export "f") (param i32) (result i32)
            (i32.add (call $host (local.get 0) (i64.const 7)) (call $reenter (local.get 0))))))");
    for (auto const seed: { 1, 2, 3, 4 })
    {
        requireAgreement(first, seedBytes(seed), InterruptionPlan {}, "the first module");
        requireAgreement(second, seedBytes(seed), InterruptionPlan {}, "the second module");
    }
}

namespace
{

/// A call of export "f" that ended as @p outcome after @p steps.
[[nodiscard]] Observation callOf(CallOutcome outcome, uint64_t steps)
{
    auto call = Observation {};
    call.exportName = "f";
    call.outcome = std::move(outcome);
    call.steps = steps;
    return call;
}

/// A call that returned @p value after @p steps.
[[nodiscard]] Observation returned(uint32_t value, uint64_t steps)
{
    return callOf(std::vector<runtime::Value> { runtime::I32 { value } }, steps);
}

/// A call that ran out of GC heap after @p steps.
[[nodiscard]] Observation outOfHeap(uint64_t steps)
{
    return callOf(runtime::Abrupt { runtime::Trap { runtime::TrapCode::AllocationLimitExceeded } }, steps);
}

/// A module observation of @p calls.
[[nodiscard]] ModuleObservation observed(std::vector<Observation> calls)
{
    return ModuleObservation { .instantiation = {}, .instantiated = {}, .calls = std::move(calls) };
}

/// @p expected and @p actual compared as @p lane compares a module whose floats are canonical.
[[nodiscard]] std::expected<Verdict, FieldDifference> laneCompare(ModuleObservation const& expected,
                                                                  ModuleObservation const& actual,
                                                                  Lane lane)
{
    return differential::compare(expected, actual, ruleOf(lane, ModuleNans::Canonical), rootRuleOf(lane));
}

/// Two exports, called in order: "fill" allocates a few hundred small arrays and returns their count, then
/// "dead" makes an array of 700 KiB, reads its length, and makes another as large while the first is dead
/// (P20 D6). Under a heap of 2 MiB, whose active half holds 1 MiB, the second fits only where the first is
/// not a root: compiled code in Production roots live references alone, the interpreters and Deterministic
/// code the whole abstract stack.
constexpr auto DeadArrayModule = std::string_view { R"((module
  (type $small (array (mut i32)))
  (type $big (array (mut i64)))
  (func (export "fill") (result i32)
    (local $i i32) (local $kept (ref null $small))
    (loop $next
      (local.set $kept (array.new $small (local.get $i) (i32.const 6)))
      (br_if $next (i32.lt_u (local.tee $i (i32.add (local.get $i) (i32.const 1))) (i32.const 300))))
    (i32.add (local.get $i) (array.get $small (local.get $kept) (i32.const 5))))
  (func (export "dead") (result i32)
    (local $first (ref null $big))
    (local.set $first (array.new_default $big (i32.const 89600)))
    (drop (array.len (local.get $first)))
    (array.len (array.new_default $big (i32.const 89600))))
  (func (export "after") (result i32)
    (array.len (array.new_default $small (i32.const 4)))))
)" };

/// The store limits DeadArrayModule runs under: the fuzzer's, with a GC heap of 2 MiB.
[[nodiscard]] runtime::StoreLimits deadArrayLimits()
{
    auto limits = FuzzLimits;
    limits.maxGcHeapBytes = uint64_t { 2 } << 20;
    return limits;
}

} // namespace

TEST_CASE("Differential.productionMayOnlySucceedMore")
{
    // Lane 2 (D6): production code roots a subset of what the reference roots, so at the first call that
    // differs the reference must be the one out of heap. Lane 1 compares that call like any other.
    auto const limited = observed({ returned(1, 10), outOfHeap(7) });
    auto const succeeded = observed({ returned(1, 10), returned(2, 12) });
    CHECK(laneCompare(limited, succeeded, Lane::Production) == Verdict::FewerRootsSucceeded);
    auto const exact = laneCompare(limited, succeeded, Lane::Deterministic);
    REQUIRE_FALSE(exact.has_value());
    CHECK(exact.error().field == "outcome");
    CHECK(exact.error().call == 2);

    // The reverse direction, production out of heap where the reference was not, is a finding.
    auto const reversed = laneCompare(succeeded, limited, Lane::Production);
    REQUIRE_FALSE(reversed.has_value());
    CHECK(reversed.error().field == "outcome");
    CHECK(reversed.error().call == 2);
    // So is a first difference at a call the reference ended any other way.
    auto const trapped = observed(
        { returned(1, 10), callOf(runtime::Abrupt { runtime::Trap { runtime::TrapCode::Unreachable } }, 7) });
    CHECK_FALSE(laneCompare(trapped, succeeded, Lane::Production).has_value());
    // The exception arena's limit is one its roots decide too (RootDecidedTraps, P20 D8).
    auto const arenaFull = observed(
        { returned(1, 10),
          callOf(runtime::Abrupt { runtime::Trap { runtime::TrapCode::ExceptionLimitExceeded } }, 7) });
    CHECK(laneCompare(arenaFull, succeeded, Lane::Production) == Verdict::FewerRootsSucceeded);
    // Both out of heap at the same step agree.
    CHECK(laneCompare(limited, limited, Lane::Production) == Verdict::Agree);
}

TEST_CASE("Differential.laneTwoStopsAfterFirstLimitDivergence")
{
    // Past the call the reference ran out of heap in, the two instances' states legitimately differ: nothing
    // after it is compared, a later call's result, its steps and the number of calls included.
    auto const expected = observed({ returned(1, 10), outOfHeap(7), returned(3, 5) });
    auto const actual = observed({ returned(1, 10), returned(2, 12), returned(4, 9), returned(5, 1) });
    CHECK(laneCompare(expected, actual, Lane::Production) == Verdict::FewerRootsSucceeded);
    // A difference before it is a finding all the same.
    auto const earlier = observed({ returned(9, 10), returned(2, 12), returned(4, 9) });
    auto const found = laneCompare(expected, earlier, Lane::Production);
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().field == "outcome");
    CHECK(found.error().call == 1);
}

TEST_CASE("Differential.laneTwoStepCountsAgree")
{
    // The root policy changes no step count (D5 charges GC work at allocation): a call before the limit's
    // that took other steps is a finding in lane 2 too.
    auto const expected = observed({ returned(1, 10), outOfHeap(7) });
    auto const stepped = observed({ returned(1, 11), returned(2, 12) });
    auto const found = laneCompare(expected, stepped, Lane::Production);
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().field == "steps");
    CHECK(found.error().call == 1);
    // When the collections run is what the roots decide (the trigger reads the live bytes after the last
    // one): lane 2 takes another count of collections, or of their polls, as agreeing; lane 1 does not.
    auto collected = observed({ returned(1, 10), returned(2, 12) });
    collected.calls.front().collections = 3;
    collected.calls.front().polls[std::to_underlying(runtime::PollSite::Collection)] = 2;
    auto const uncollected = observed({ returned(1, 10), returned(2, 12) });
    CHECK(laneCompare(collected, uncollected, Lane::Production) == Verdict::Agree);
    CHECK_FALSE(laneCompare(collected, uncollected, Lane::Deterministic).has_value());

    // And on real code: "fill"'s steps, and everything else of it, are the reference's in both lanes; "dead"
    // runs out of heap on the reference and in Deterministic code, which root its dead array, and succeeds in
    // Production code, which does not, after which "after" is not compared.
    if (!hasCompiledEngine())
        SKIP("this host has no compiled engine");
    auto const module = compiled(DeadArrayModule);
    auto const limits = deadArrayLimits();
    for (auto const lane: EveryLane)
    {
        INFO("lane " << nameOf(lane));
        auto const runner = DifferentialRunner {
            participantsOf(Engines::Compiled, lane), lane, limits, InterruptionPlan {}, EveryRunObserved
        };
        auto const outcome = runner.run(module, seedBytes(1));
        requireNoFinding(outcome, "the dead array module");
        CHECK(verdictOf(outcome)
              == (lane == Lane::Production ? Verdict::FewerRootsSucceeded : Verdict::Agree));
    }
    // With heap enough for both arrays, every call agrees in lane 2, steps included, though the reference's
    // collections, which keep the dead array, may come at other calls than Production code's.
    auto const roomy = DifferentialRunner { participantsOf(Engines::Compiled, Lane::Production),
                                            Lane::Production,
                                            FuzzLimits,
                                            InterruptionPlan {},
                                            EveryRunObserved };
    auto const roomyOutcome = roomy.run(module, seedBytes(1));
    requireNoFinding(roomyOutcome, "the dead array module with room");
    CHECK(verdictOf(roomyOutcome) == Verdict::Agree);
}

// ---------------------------------------------------------------------------------------------------------------
// GC (P20 Task 14)

namespace
{

/// A list that grows until the heap holds no more of it, and one whose nodes are garbage at once.
constexpr auto AllocationLimitModule = std::string_view { R"(
(module
  (type $node (struct (field i32) (field (ref null $node))))
  (func (export "fill") (param i32) (result i32)
    (local $list (ref null $node)) (local $n i32)
    (loop $grow
      (local.set $list (struct.new $node (local.get $n) (local.get $list)))
      (local.set $n (i32.add (local.get $n) (i32.const 1)))
      (br $grow))
    (local.get $n))
  (func (export "churn") (param i32) (result i32)
    (local $n i32)
    (loop $grow
      (drop (struct.new $node (local.get $n) (ref.null $node)))
      (local.set $n (i32.add (local.get $n) (i32.const 1)))
      (br_if $grow (i32.lt_u (local.get $n) (i32.const 5000))))
    (local.get $n)))
)" };

/// The same graph, a pair of two references to one leaf, built directly, after garbage and leaf first, and a
/// graph that differs from it only in that its two references name two equal leaves.
constexpr auto GraphModule = std::string_view { R"(
(module
  (type $pair (struct (field i32) (field (ref null $pair)) (field (ref null $pair))))
  (type $bytes (array (mut i8)))
  (func $leaf (result (ref $pair)) (struct.new $pair (i32.const 2) (ref.null $pair) (ref.null $pair)))
  (func (export "direct") (param i32) (result anyref)
    (local $leaf (ref null $pair))
    (local.set $leaf (call $leaf))
    (struct.new $pair (i32.const 1) (local.get $leaf) (local.get $leaf)))
  (func (export "afterGarbage") (param i32) (result anyref)
    (local $leaf (ref null $pair))
    (drop (array.new_default $bytes (i32.const 1000)))
    (local.set $leaf (call $leaf))
    (drop (array.new_default $bytes (i32.const 333)))
    (struct.new $pair (i32.const 1) (local.get $leaf) (local.get $leaf)))
  (func (export "twoLeaves") (param i32) (result anyref)
    (struct.new $pair (i32.const 1) (call $leaf) (call $leaf)))))" };

/// A list of `n` nodes, and an array of `n` i32 elements, each returned.
constexpr auto LongListModule = std::string_view { R"(
(module
  (type $node (struct (field i32) (field (ref null $node))))
  (type $numbers (array (mut i32)))
  (func (export "list") (param $n i32) (result anyref)
    (local $list (ref null $node))
    (block $done
      (loop $grow
        (br_if $done (i32.eqz (local.get $n)))
        (local.set $list (struct.new $node (local.get $n) (local.get $list)))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $grow)))
    (local.get $list))
  (func (export "numbers") (param $n i32) (result anyref) (array.new_default $numbers (local.get $n)))))" };

/// The reference's unobserved observation of @p module, every call.
[[nodiscard]] ModuleObservation observedByReference(std::string_view module,
                                                    runtime::StoreLimits const& limits)
{
    auto const runner = DifferentialRunner {
        { referenceParticipant(), referenceParticipant() }, Lane::Deterministic, limits, InterruptionPlan {}
    };
    auto const bytes = compiled(module);
    auto const observations = runner.observe(bytes, seedBytes(1));
    REQUIRE(observations.has_value());
    REQUIRE(observations->front().observation.has_value());
    return *observations->front().observation;
}

} // namespace

TEST_CASE("Differential.allocationLimitAtSameSite")
{
    // A list that keeps every node fills the heap: every participant traps AllocationLimitExceeded at the
    // same allocation, so with the same steps, under the stress collector too (D5, D6); one that drops its
    // nodes collects and returns. Task 17 adds the fast interpreter as a participant.
    auto limits = FuzzLimits;
    limits.maxGcHeapBytes = uint64_t { 64 } << 10;
    auto const participants = std::to_array({ referenceParticipant() });
    auto const runner = DifferentialRunner {
        underStressCollector(participants), Lane::Deterministic, limits, InterruptionPlan {}
    };
    auto const module = compiled(AllocationLimitModule);
    auto const observations = runner.observe(module, seedBytes(1));
    REQUIRE(observations.has_value());
    for (auto const& observation: *observations)
    {
        INFO(observation.participant);
        REQUIRE(observation.observation.has_value());
        auto const& fill = observation.observation->calls.front();
        REQUIRE(fill.exportName == "fill");
        REQUIRE(std::holds_alternative<runtime::Abrupt>(fill.outcome));
        auto const* trap = std::get_if<runtime::Trap>(&std::get<runtime::Abrupt>(fill.outcome));
        REQUIRE(trap != nullptr);
        CHECK(trap->code == runtime::TrapCode::AllocationLimitExceeded);
        auto const& churn = observation.observation->calls[1];
        CHECK(std::holds_alternative<std::vector<runtime::Value>>(churn.outcome));
        CHECK(churn.collections > 0);
    }
    auto const verdict = runner.compare(module, seedBytes(1), *observations);
    if (!verdict)
        FAIL(verdict.error().field << ": " << verdict.error().expected << " / " << verdict.error().actual);
    CHECK(*verdict == Verdict::Agree);
}

TEST_CASE("Differential.observedReferenceIgnoresAddresses")
{
    // The same graph built in two orders, at other offsets: equal observations; a graph that differs only in
    // its sharing: another.
    auto const observation = observedByReference(GraphModule, FuzzLimits);
    REQUIRE(observation.calls.size() >= 3);
    auto const& direct = observation.calls[0];
    auto const& afterGarbage = observation.calls[1];
    auto const& twoLeaves = observation.calls[2];
    REQUIRE(direct.references.size() == 1);
    REQUIRE(afterGarbage.references.size() == 1);
    REQUIRE(twoLeaves.references.size() == 1);
    CHECK(direct.outcome == afterGarbage.outcome);
    CHECK(direct.references == afterGarbage.references);
    CHECK(direct.references.front().walk == ReferenceWalk::Complete);
    CHECK(direct.references.front().type == twoLeaves.references.front().type);
    CHECK(direct.references.front().graph != twoLeaves.references.front().graph);
    // And the heap holds more after the garbage: the objects lie elsewhere.
    CHECK(afterGarbage.gcLiveBytes > direct.gcLiveBytes);
}

TEST_CASE("Differential.observedReferenceDigestIsBounded")
{
    // A list of 10^6 nodes: the walk stops at MaxObservedObjects and says so; an array of 10^5 i32 elements
    // stops at MaxObservedFieldBytes; a list of ten is walked whole.
    auto limits = FuzzLimits;
    limits.maxSteps = 100'000'000;
    limits.maxGcHeapBytes = uint64_t { 256 } << 20;
    auto const module = compiled(LongListModule);
    auto const validated = loadForComparison(module);
    REQUIRE(validated.has_value());
    // Each export is called with the argument it needs, which a runner's seed would not give it.
    auto allocator = runtime::HeapMemoryAllocator {};
    auto store = runtime::Store { limits, runtime::StoreServices { .allocator = allocator } };
    auto executor = reference::ReferenceInterpreter {};
    auto const instance = runtime::instantiate(store, executor, *validated, {});
    REQUIRE(instance.has_value());
    auto const call = [&](std::string_view name, uint32_t argument) {
        auto const& exports = store.moduleInstance(*instance).exports;
        auto const found =
            std::ranges::find_if(exports, [&](auto const& entry) { return entry.first == name; });
        REQUIRE(found != exports.end());
        auto const args = std::array<runtime::Value, 1> { runtime::I32 { argument } };
        auto results = std::array<runtime::Value, 1> {};
        REQUIRE(runtime::invokeChecked(store, executor, found->second.address, args, results)
                    .outcome.has_value());
        return observeReference(store, std::get<runtime::Ref>(results[0]));
    };
    CHECK(call("list", 10).walk == ReferenceWalk::Complete);
    CHECK(call("list", 1'000'000).walk == ReferenceWalk::Truncated);
    CHECK(call("numbers", 100'000).walk == ReferenceWalk::Truncated);
    CHECK(call("numbers", 100).walk == ReferenceWalk::Complete);
}

TEST_CASE("Differential.stressLaneKeepsExactPeers")
{
    // A participant compared bit for bit with an exact peer (a guard-page one with the compiled engine
    // checking explicitly) runs on the stress lane beside its peer's stressed copy, which it names: the
    // unstressed peer is not in the lane, and the runner requires the peer it names to be (the guard target's
    // stress rows failed that precondition on every input).
    auto peer = referenceParticipant();
    peer.name = "peer";
    auto checked = referenceParticipant();
    checked.name = "checked";
    checked.exactPeer = "peer";
    auto const participants = std::to_array({ referenceParticipant(), peer, checked });
    auto const lane = underStressCollector(participants);
    for (auto const& participant: lane)
    {
        if (!participant.exactPeer)
            continue;
        INFO(participant.name);
        CHECK(participant.exactPeer == std::string_view { "peer.stress" });
        CHECK(std::ranges::contains(lane, *participant.exactPeer, &Participant::name));
    }
    CHECK(std::ranges::count_if(
              lane, [](Participant const& participant) { return participant.exactPeer.has_value(); })
          == 1);
}
