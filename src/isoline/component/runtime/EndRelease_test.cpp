// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Extern.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/HostEnds.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/StreamBuiltins.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::binary::Asyncness;
using isoline::component::canonical::EndValue;
using isoline::component::canonical::ResourceValue;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::CopyDirection;
using isoline::component::runtime::elementsOf;
using isoline::component::runtime::ElementType;
using isoline::component::runtime::End;
using isoline::component::runtime::EndBytes;
using isoline::component::runtime::GuestBufferSite;
using isoline::component::runtime::HostResourceIdentity;
using isoline::component::runtime::HostResourceImport;
using isoline::component::runtime::IElementBuffer;
using isoline::component::runtime::IHostResourceDestructor;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::IReadableBuffer;
using isoline::component::runtime::makeGuestBuffer;
using isoline::component::runtime::ResolvedImports;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::WaitableEntry;
using isoline::component::runtime::WaitableKind;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::CallOutcome;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::liftedExport;
using isoline::component::runtime::testing::trapCodeOf;

namespace
{

/// A root component importing the resource type `r`, `mk` (which makes an own<r>), `mark` and `host`, with
/// two nested ones: W, whose async-typed `w` calls `mark` on a thread of its own, and B, with a memory.
/// - `keep` stores mk's own at address 0 of the root's memory;
/// - `start` calls w through an `async` lower, and returns whether or not w did;
/// - `to-host`, `to-guest` pass their two handle indices to `host` and to B's `take`, as a stream<u8> and an
///   own<r>; `take` traps;
/// - `site` and `b-site`, never called, name the memory of the root and of B, and those two types.
constexpr auto EndsComponent = std::string_view { R"((component
  (import "r" (type $r (sub resource)))
  (import "mk" (func $mk (result (own $r))))
  (import "mark" (func $mark))
  (import "host" (func $host (param "s" (stream u8)) (param "o" (own $r))))
  (component $W
    (import "mark" (func $mark))
    (core func $mark (canon lower (func $mark)))
    (core module $m
      (import "" "mark" (func $mark))
      (func (export "w") (call $mark)))
    (core instance $i (instantiate $m (with "" (instance (export "mark" (func $mark))))))
    (func (export "w") async (canon lift (core func $i "w") async)))
  (instance $w (instantiate $W (with "mark" (func $mark))))
  (component $B
    (import "r" (type $r (sub resource)))
    (core module $m
      (memory (export "mem") 1)
      (func (export "take") (param i32 i32) unreachable))
    (core instance $i (instantiate $m))
    (alias core export $i "mem" (core memory $mem))
    (func (export "take") (param "s" (stream u8)) (param "o" (own $r))
      (canon lift (core func $i "take") (memory $mem))))
  (instance $b (instantiate $B (with "r" (type $r))))
  (core func $mk-core (canon lower (func $mk)))
  (core func $host-core (canon lower (func $host)))
  (core func $take-core (canon lower (func $b "take")))
  (core func $w-core (canon lower (func $w "w") async))
  (core module $m
    (import "" "mk" (func $mk (result i32)))
    (import "" "host" (func $host (param i32 i32)))
    (import "" "take" (func $take (param i32 i32)))
    (import "" "w" (func $w (result i32)))
    (memory (export "mem") 1)
    (func (export "keep") (i32.store (i32.const 0) (call $mk)))
    (func (export "start") (drop (call $w)))
    (func (export "to-host") (param i32 i32) (call $host (local.get 0) (local.get 1)))
    (func (export "to-guest") (param i32 i32) (call $take (local.get 0) (local.get 1))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mk" (func $mk-core))
    (export "host" (func $host-core))
    (export "take" (func $take-core))
    (export "w" (func $w-core))))))
  (alias core export $i "mem" (core memory $mem))
  (func (export "keep") (canon lift (core func $i "keep")))
  (func (export "start") (canon lift (core func $i "start")))
  (func (export "to-host") (param "s" u32) (param "o" u32) (canon lift (core func $i "to-host")))
  (func (export "to-guest") (param "s" u32) (param "o" u32) (canon lift (core func $i "to-guest")))
  (func (export "site") (param "s" (stream u8)) (param "o" (own $r))
    (canon lift (core func $i "to-host") (memory $mem)))
  (export "b-site" (func $b "take")))
)" };

/// The representation of the own `mk` makes.
constexpr auto MadeRep = uint32_t { 7 };

/// A host resource's destructor that records each representation, then runs @ref then, if any.
class ScriptedDestructor final: public IHostResourceDestructor
{
  public:
    void destroy(uint32_t rep) noexcept override
    {
        destroyed.push_back(rep);
        if (then)
            then();
    }

    std::function<void()> then {};      ///< What a destruction runs.
    std::vector<uint32_t> destroyed {}; ///< Each representation destroyed, in order.
};

/// A writer's buffer that runs a function when it is destroyed.
class ProbeBuffer final: public IReadableBuffer
{
  public:
    explicit ProbeBuffer(std::function<void()> atEnd): _atEnd { std::move(atEnd) } {}
    ProbeBuffer(ProbeBuffer const&) = delete;
    ProbeBuffer& operator=(ProbeBuffer const&) = delete;
    ProbeBuffer(ProbeBuffer&&) = delete;
    ProbeBuffer& operator=(ProbeBuffer&&) = delete;
    ~ProbeBuffer() override { _atEnd(); }

    [[nodiscard]] uint32_t remain() const noexcept override { return 1; }
    [[nodiscard]] uint32_t progress() const noexcept override { return 0; }
    [[nodiscard]] std::expected<Values, Trap> read(uint32_t) override
    {
        return std::unexpected { Trap { .code = TrapCode::StoreDeleted } };
    }

  private:
    std::function<void()> _atEnd;
};

/// How a store releases its records.
enum class Release : uint8_t
{
    Lockdown, ///< A trap locked it down, and its outermost entry returns.
    Teardown, ///< It is destroyed, never having locked down.
};

/// The two ends of a pair, by address: stale once their table destroyed them.
struct Ends
{
    EndValue readerRef;
    EndValue writerRef;
    End* reader;
    End* writer;
};

/// An instance of EndsComponent, whose `host` fails as embedderFailure().
struct EndsRig
{
    explicit EndsRig(HarnessOptions const& options = asyncOptions(isoline::api::ExecutionEngine::Reference)):
        harness { componentOfText(EndsComponent), options }
    {
    }

    EndsRig(EndsRig const&) = delete;
    EndsRig& operator=(EndsRig const&) = delete;
    EndsRig(EndsRig&&) = delete;
    EndsRig& operator=(EndsRig&&) = delete;
    ~EndsRig() = default;

    /// The root's imports.
    [[nodiscard]] ResolvedImports imports()
    {
        auto resolved = ResolvedImports {};
        resolved.values.emplace_back(HostResourceImport { .identity = resource, .destructor = destructor });
        resolved.values.emplace_back(
            hostFunction([this](ComponentStore& in,
                                Values const&,
                                ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
                auto const type = in.hostResourceTypeOf(*resource);
                if (!type)
                    return std::unexpected { embedderFailure() };
                results.resource(ResourceValue { .type = *type, .rep = MadeRep });
                return {};
            }));
        resolved.values.emplace_back(hostFunction([this](ComponentStore&, Values const&, ValueBuilder&)
                                                      -> std::expected<void, isoline::api::HostFailure> {
            if (onMark)
                onMark();
            return {};
        }));
        resolved.values.emplace_back(hostFunction([this](ComponentStore&, Values const& args, ValueBuilder&)
                                                      -> std::expected<void, isoline::api::HostFailure> {
            received = args.root(0).endValue();
            return std::unexpected { embedderFailure() };
        }));
        resolved.imports = { 0, 1, 2, 3 };
        return resolved;
    }

    /// The type of parameter @p index of the export @p site: 0 a stream<u8>, whose elements it gives, 1 an
    /// own<r>.
    [[nodiscard]] ElementType elementOf(std::string_view site, std::size_t index)
    {
        auto const& side = liftedExport(store, root, site).side;
        auto const& type = (*side.arena)[liftedExport(store, root, site).type];
        auto const param = type.params[index].second;
        return index == 0 ? elementsOf(*side.arena, param, *side.bindings)
                          : ElementType { .arena = side.arena, .element = param };
    }

    /// A stream of @p site's streams: its first parameter's type, as an element.
    [[nodiscard]] ElementType streamElementOf(std::string_view site)
    {
        auto const& side = liftedExport(store, root, site).side;
        auto const param = (*side.arena)[liftedExport(store, root, site).type].params.front().second;
        return ElementType { .arena = side.arena,
                             .element = param,
                             .identity = side.bindings->elementTypeOf(param) };
    }

    /// A new pair of @p readable's kind of @p type, both ends held by the root, at handles of its table.
    [[nodiscard]] Ends pairOf(WaitableKind readable, ElementType const& type)
    {
        auto const made = store.ends().newPair(readable, type, root);
        REQUIRE(made.has_value());
        auto const ends = Ends { .readerRef = made->first,
                                 .writerRef = made->second,
                                 .reader = store.ends().find(made->first),
                                 .writer = store.ends().find(made->second) };
        for (auto* const end: { ends.reader, ends.writer })
            end->rekey(root, hold(WaitableEntry { .kind = end->kind(), .waitable = end }), type);
        return ends;
    }

    /// Adds @p entry to the root's table.
    /// @return Its index.
    [[nodiscard]] uint32_t hold(isoline::component::runtime::HandleEntry entry)
    {
        auto const index = store.instanceState(root).handles.add(entry);
        REQUIRE(index.has_value());
        return *index;
    }

    /// Starts a copy of @p end through a guest buffer of @p length elements at @p pointer of the memory
    /// @p site names.
    void copyThrough(
        End& end, std::string_view site, CopyDirection direction, uint64_t pointer, uint64_t length)
    {
        auto const& function = liftedExport(store, root, site);
        auto const copied = end.copy(Asyncness::Async, direction, [&] {
            return makeGuestBuffer(store,
                                   GuestBufferSite { .instance = function.side.instance,
                                                     .side = function.side,
                                                     .options = &function.options },
                                   end.elementType(),
                                   direction,
                                   pointer,
                                   length);
        });
        REQUIRE(copied.has_value());
    }

    /// Starts a copy of @p end, a writer, through a host buffer that runs @p atEnd when it is destroyed.
    static void probeCopy(End& end, std::function<void()> atEnd)
    {
        auto const copied = end.copy(Asyncness::Async, CopyDirection::Write, [&] {
            return std::expected<std::unique_ptr<IElementBuffer>, Trap> { std::make_unique<ProbeBuffer>(
                std::move(atEnd)) };
        });
        REQUIRE(copied.has_value());
    }

    /// Calls the export @p name with two u32s.
    [[nodiscard]] CallOutcome callWithHandles(std::string_view name, uint32_t stream, uint32_t own)
    {
        return call(store, root, name, [&](ValueBuilder& arguments) {
            arguments.scalar(stream);
            arguments.scalar(own);
        });
    }

    /// Releases the store's records as @p how says.
    void release(Release how)
    {
        if (how == Release::Teardown)
        {
            harness.store.reset();
            return;
        }
        store.lockDown();
        store.unwindIfLockedDown();
    }

    std::shared_ptr<HostResourceIdentity const> resource =
        std::make_shared<HostResourceIdentity const>(HostResourceIdentity { .name = "r" });
    std::shared_ptr<ScriptedDestructor> destructor = std::make_shared<ScriptedDestructor>();
    std::function<void()> onMark {};     ///< What `mark` runs.
    std::optional<EndValue> received {}; ///< The end `host` was last passed.
    Harness harness;
    ComponentStore& store = *harness.store; ///< Dangling once the store is destroyed.
    uint32_t root = harness.instance(imports());
};

} // namespace

TEST_CASE("Streams.releaseEndsPendingCopies")
{
    // Both directions pending: a writer offering an own<r> from the root's memory, a reader whose buffer lies
    // in B's, in a waitable set; and an end lifted out of its holder's table, passing. The release ends the
    // copies first, while the handle tables still name the ends and the own, then destroys the own once,
    // then the ends: no EndRef names one afterwards, and their bytes come back.
    auto const how = GENERATE(Release::Lockdown, Release::Teardown);
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const liveBytes = store.liveBytes();
    auto const baseline = how == Release::Lockdown ? liveBytes->live() : 0;
    REQUIRE(call(store, rig.root, "keep").result.has_value());

    auto const owns = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 1));
    rig.copyThrough(*owns.writer, "site", CopyDirection::Write, 0, 1);
    auto const bytes = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    auto const set = store.waitables().createSet();
    REQUIRE(set.has_value());
    std::ignore = rig.hold(isoline::component::runtime::WaitableSetEntry { .set = &set->get() });
    bytes.reader->join(&set->get());
    rig.copyThrough(*bytes.reader, "b-site", CopyDirection::Read, 0, 4);
    auto const passing = rig.pairOf(WaitableKind::ReadableFuture, rig.elementOf("site", 0));
    REQUIRE(store.instanceState(rig.root).handles.remove(passing.reader->index()).has_value());
    passing.reader->release();

    // A third copy's buffer tells when the copies end.
    auto handlesAtCopyEnd = uint32_t { 0 };
    auto destroyedAtCopyEnd = std::size_t { 99 };
    auto endsAtCopyEnd = std::size_t { 0 };
    auto tasksAtCopyEnd = std::size_t { 99 };
    auto const probe = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    EndsRig::probeCopy(*probe.writer, [&] {
        handlesAtCopyEnd = store.resources().budget().used();
        destroyedAtCopyEnd = rig.destructor->destroyed.size();
        endsAtCopyEnd = store.ends().live();
        tasksAtCopyEnd = store.resources().tasks().size();
    });
    CHECK(store.ends().live() == 8);
    // A task that an unwound call leaves unresolved: gone before the copies are.
    std::ignore = store.resources().tasks().begin(rig.root, TaskExclusivity::Exclusive);

    // The own's destructor calls back into the store, which refuses; the ends its tables named still live.
    auto endsAtDestruction = std::size_t { 0 };
    auto reentered = std::vector<TrapCode> {};
    auto instantiated = std::optional<InstantiationFailureKind> {};
    rig.destructor->then = [&] {
        endsAtDestruction = store.ends().live();
        reentered.push_back(trapCodeOf(call(store, rig.root, "keep")));
        auto const again = store.instantiate(rig.harness.component->code(), rig.imports());
        if (!again)
            instantiated = again.error().kind;
    };
    rig.release(how);

    CHECK(handlesAtCopyEnd > 0);
    CHECK(destroyedAtCopyEnd == 0);
    CHECK(endsAtCopyEnd == 8);
    CHECK(tasksAtCopyEnd == 0);
    CHECK(endsAtDestruction == 8);
    CHECK(reentered == std::vector<TrapCode> { TrapCode::CannotEnter });
    CHECK(instantiated == InstantiationFailureKind::Reentrant);
    CHECK(rig.destructor->destroyed == std::vector<uint32_t> { MadeRep });
    CHECK(liveBytes->live() == baseline);
    if (how == Release::Teardown)
        return;

    CHECK(store.ends().live() == 0);
    for (auto const& pair: { owns, bytes, passing, probe })
    {
        CHECK(store.ends().find(pair.readerRef) == nullptr);
        CHECK(store.ends().find(pair.writerRef) == nullptr);
    }
    CHECK(store.resources().budget().used() == 0);
    CHECK(store.waitables().sets() == 0);
    // The store's end finds nothing more.
    rig.harness.store.reset();
    CHECK(rig.destructor->destroyed.size() == 1);
    CHECK(liveBytes->live() == 0);
}

TEST_CASE("Streams.releaseEndsBufferedAndPending")
{
    // An end no table names, passing in the payload a pending copy of another stream holds lifted; and one in
    // a waitable set with an event nobody took. The copy's buffer gives the payload back, then both ends go,
    // the one leaving its set's pending events, and every byte comes back.
    auto const how = GENERATE(Release::Lockdown, Release::Teardown);
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const liveBytes = store.liveBytes();
    auto const baseline = how == Release::Lockdown ? liveBytes->live() : 0;

    auto const inner = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    REQUIRE(store.instanceState(rig.root).handles.remove(inner.reader->index()).has_value());
    inner.reader->release();
    auto const ofStreams = rig.streamElementOf("site");
    auto builder = ValueBuilder { *ofStreams.arena, std::array { *ofStreams.element }, liveBytes };
    builder.endValue(inner.readerRef);
    auto payload = builder.finish();
    REQUIRE(payload.has_value());
    auto const outer = rig.pairOf(WaitableKind::ReadableStream, ofStreams);
    auto endsAtCopyEnd = std::size_t { 0 };
    EndsRig::probeCopy(*outer.writer, [&, held = std::make_shared<Values>(std::move(*payload))] {
        endsAtCopyEnd = held->root(0).endValue() == inner.readerRef ? store.ends().live() : 99;
    });

    auto const told = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    auto const set = store.waitables().createSet();
    REQUIRE(set.has_value());
    std::ignore = rig.hold(isoline::component::runtime::WaitableSetEntry { .set = &set->get() });
    told.reader->join(&set->get());
    REQUIRE(told.writer->dropEnd().has_value());
    REQUIRE(told.reader->hasPendingEvent());

    rig.release(how);
    CHECK(endsAtCopyEnd == 5);
    CHECK(liveBytes->live() == baseline);
    if (how == Release::Teardown)
        return;
    CHECK(store.ends().live() == 0);
    CHECK(store.ends().find(inner.readerRef) == nullptr);
    CHECK(store.ends().find(told.readerRef) == nullptr);
    CHECK(store.waitables().sets() == 0);
}

TEST_CASE("Streams.anEndMovesInAPayload")
{
    // stream<stream<u8>>, copied between two instances' buffers: the inner reader leaves the writer's table
    // and enters the reader's, at the index the copy writes to the reader's memory.
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const inner = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    auto const outer = rig.pairOf(WaitableKind::ReadableStream, rig.streamElementOf("site"));
    auto const& writing = liftedExport(store, rig.root, "site");
    auto const& reading = liftedExport(store, rig.root, "b-site");
    auto const guest = reading.side.instance;
    REQUIRE(guest != rig.root);
    outer.reader->release();
    outer.reader->rekey(guest, 1000, rig.streamElementOf("b-site"));
    auto const memoryOf = [&](auto const& function) {
        auto const bytes = store.coreStore().memoryRange(*function.options.memory, 0, 64);
        REQUIRE(bytes.has_value());
        return *bytes;
    };
    REQUIRE(inner.reader->index() < 256);
    memoryOf(writing)[8] = static_cast<std::byte>(inner.reader->index());
    auto const left = inner.reader->index();
    rig.copyThrough(*outer.writer, "site", CopyDirection::Write, 8, 1);
    rig.copyThrough(*outer.reader, "b-site", CopyDirection::Read, 16, 1);

    CHECK_FALSE(store.instanceState(rig.root).handles.get(left).has_value());
    CHECK(inner.reader->owner() == guest);
    CHECK(inner.reader->elementType().identity == rig.elementOf("b-site", 0).identity);
    CHECK(static_cast<uint32_t>(memoryOf(reading)[16]) == inner.reader->index());
    auto const entry = store.instanceState(guest).handles.get(inner.reader->index());
    REQUIRE(entry.has_value());
    CHECK(std::get<WaitableEntry>(entry->get()).waitable == inner.reader);
}

namespace
{

/// A host's side that is never asked: an idle producer or consumer.
class IdleEndpoint final: public isoline::component::runtime::IHostEndpoint
{
  public:
    [[nodiscard]] std::expected<isoline::component::runtime::HostProgress, isoline::api::HostFailure> serve(
        IElementBuffer&,
        isoline::component::runtime::HostFinish,
        isoline::component::runtime::CompletionHandle const&) noexcept override
    {
        return isoline::component::runtime::HostProgress::Pending;
    }

    [[nodiscard]] bool accepts(isoline::component::types::TypeArena const&,
                               std::optional<isoline::component::types::TypeId>) const noexcept override
    {
        return true;
    }
};

} // namespace

namespace
{

/// A host's side whose answers a test scripts.
class ScriptedEndpoint final: public isoline::component::runtime::IHostEndpoint
{
  public:
    using Answer = std::expected<isoline::component::runtime::HostProgress, isoline::api::HostFailure>;

    explicit ScriptedEndpoint(std::function<Answer()> answer): _answer { std::move(answer) } {}

    [[nodiscard]] Answer serve(IElementBuffer&,
                               isoline::component::runtime::HostFinish,
                               isoline::component::runtime::CompletionHandle const& record) noexcept override
    {
        ++serves;
        wake = record;
        return _answer();
    }

    [[nodiscard]] bool accepts(isoline::component::types::TypeArena const&,
                               std::optional<isoline::component::types::TypeId>) const noexcept override
    {
        return true;
    }

    int serves = 0;                                                    ///< How often it was asked.
    std::optional<isoline::component::runtime::CompletionHandle> wake; ///< What wakes it, once asked.

  private:
    std::function<Answer()> _answer;
};

/// A reader's buffer of one element nothing is ever written to.
class EmptyBuffer final: public isoline::component::runtime::IWritableBuffer
{
  public:
    [[nodiscard]] uint32_t remain() const noexcept override { return 1; }
    [[nodiscard]] uint32_t progress() const noexcept override { return 0; }
    [[nodiscard]] std::expected<void, isoline::component::canonical::Trap> write(
        isoline::component::canonical::Values const&, uint32_t) override
    {
        return {};
    }
};

/// A guest's readable end whose writer @p endpoint is, held by the root.
[[nodiscard]] isoline::component::runtime::End& readerOfHost(EndsRig& rig,
                                                             std::shared_ptr<ScriptedEndpoint> endpoint)
{
    auto& ends = rig.store.ends();
    auto const type = rig.elementOf("site", 0);
    auto const made = ends.newPair(WaitableKind::ReadableStream, type, rig.root);
    REQUIRE(made.has_value());
    ends.find(made->second)->release();
    REQUIRE(ends.attachHost(made->second, std::move(endpoint), rig.store.completions()).has_value());
    auto& reader = *ends.find(made->first);
    reader.rekey(rig.root, rig.hold(WaitableEntry { .kind = reader.kind(), .waitable = &reader }), type);
    return reader;
}

/// @p reader's asynchronous read of one element.
[[nodiscard]] std::expected<void, isoline::component::canonical::Trap> readOne(
    isoline::component::runtime::End& reader)
{
    return reader.copy(
        isoline::component::binary::Asyncness::Async, isoline::component::runtime::CopyDirection::Read, [] {
            return std::expected<std::unique_ptr<IElementBuffer>, isoline::component::canonical::Trap> {
                std::make_unique<EmptyBuffer>()
            };
        });
}

} // namespace

TEST_CASE("Streams.hostAnswersNobodyAskedForTrap")
{
    // A host that reports a cancellation nobody asked for, or a copy completed with nothing moved, fails the
    // guest's copy, at once or when a wake asks it again.
    using isoline::component::runtime::HostProgress;
    auto const answer = GENERATE(HostProgress::Cancelled, HostProgress::Completed);
    auto rig = EndsRig {};

    SECTION("at once")
    {
        auto const endpoint = std::make_shared<ScriptedEndpoint>([answer] { return answer; });
        auto const read = readOne(readerOfHost(rig, endpoint));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().code == TrapCode::HostEndFailed);
        CHECK(endpoint->serves == 1);
    }

    SECTION("after a wake")
    {
        auto next = HostProgress::Pending;
        auto const endpoint = std::make_shared<ScriptedEndpoint>([&next] { return next; });
        REQUIRE(readOne(readerOfHost(rig, endpoint)).has_value());
        REQUIRE(endpoint->wake.has_value());
        next = answer;
        endpoint->wake->post();
        auto const invocation = rig.store.coreStore().openInvocation();
        auto const drained = rig.store.completions().drain(rig.store);
        REQUIRE_FALSE(drained.has_value());
        CHECK(isoline::component::runtime::testing::trapCodeOf(drained.error()) == TrapCode::HostEndFailed);
        CHECK(endpoint->serves == 2);
    }
}

TEST_CASE("Streams.aStoreReleasedUnderAServeEndsIt")
{
    // The host's answer may come after a lockdown's release freed both ends: the serve touches neither.
    auto rig = EndsRig {};
    auto const endpoint = std::make_shared<ScriptedEndpoint>([&rig]() -> ScriptedEndpoint::Answer {
        rig.store.lockDown();
        rig.store.unwindIfLockedDown();
        return isoline::component::runtime::HostProgress::Completed;
    });
    CHECK(readOne(readerOfHost(rig, endpoint)).has_value());
    CHECK(rig.store.ends().live() == 0);
}

TEST_CASE("Streams.wakesOfAnEndWithoutAHostDoNothing")
{
    auto rig = EndsRig {};
    auto const ends = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    CHECK(ends.reader->wakeHost().has_value());
    // Nor does one of an end that is gone.
    auto const gone = ends.readerRef;
    ends.reader->dropUnchecked();
    CHECK(isoline::component::runtime::makeHostWake(gone)->complete(rig.store).has_value());
}

TEST_CASE("Streams.forwardServesAPendingReadFromTheHost")
{
    // A host's stream forwarded into one whose reader waits already: the host is asked for that read.
    using isoline::component::runtime::HostProgress;
    auto rig = EndsRig {};
    auto const endpoint = std::make_shared<ScriptedEndpoint>([] { return HostProgress::Pending; });
    auto& source = readerOfHost(rig, endpoint);
    auto const waiting = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    REQUIRE(readOne(*waiting.reader).has_value());
    CHECK(endpoint->serves == 0);
    REQUIRE(End::forward(source, *waiting.writer).has_value());
    CHECK(endpoint->serves == 1);
    CHECK(waiting.reader->otherHostPeer() != nullptr);
}

TEST_CASE("Streams.forwardOfTwoHostsIsRefused")
{
    // End::forward() itself refuses two hosts, and leaves all four ends as they were.
    auto rig = EndsRig {};
    auto const idle = [] {
        return isoline::component::runtime::HostProgress::Pending;
    };
    auto& source = readerOfHost(rig, std::make_shared<ScriptedEndpoint>(idle));
    auto const type = rig.elementOf("site", 0);
    auto const made = rig.store.ends().newPair(WaitableKind::ReadableStream, type, rig.root);
    REQUIRE(made.has_value());
    rig.store.ends().find(made->first)->release();
    REQUIRE(rig.store.ends().attachHost(
        made->first, std::make_shared<ScriptedEndpoint>(idle), rig.store.completions()));
    auto const live = rig.store.ends().live();
    auto const forwarded = End::forward(source, *rig.store.ends().find(made->second));
    REQUIRE_FALSE(forwarded.has_value());
    CHECK(forwarded.error().code == TrapCode::ForwardHostToHost);
    CHECK(rig.store.ends().live() == live);
}

TEST_CASE("Streams.anEndRolledBackIsTheHostsAgain")
{
    // A lowering gives a guest an end the host holds, and rolls back: the host's hold counts again.
    auto rig = EndsRig {};
    auto const type = rig.elementOf("site", 0);
    auto const ends = rig.pairOf(WaitableKind::ReadableStream, type);
    ends.reader->release();
    auto const before = rig.store.ends().hostHeld();
    ends.reader->holdForHost(7);
    CHECK(rig.store.ends().hostHeld() == before + 1);
    ends.reader->rekey(rig.root, 1, type);
    CHECK(rig.store.ends().hostHeld() == before);
    ends.reader->release();
    CHECK(rig.store.ends().hostHeld() == before + 1);
    CHECK(ends.reader->hostHold() == 7U);
}

TEST_CASE("Streams.streamNewWithoutRoomMakesNothing")
{
    // Whichever of the pair and its two handles the budget has no room for, the built-in traps.
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const type = rig.elementOf("site", 0);
    auto& budget = *store.liveBytes();
    auto refusals = 0;
    for (auto const room: std::views::iota(uint64_t { 0 }, uint64_t { 4096 }))
    {
        auto const taken = budget.available() - std::min(budget.available(), room);
        REQUIRE(budget.charge(taken).has_value());
        auto const made =
            isoline::component::runtime::streamNew(store, rig.root, WaitableKind::ReadableStream, type);
        budget.release(taken);
        if (made)
            break;
        ++refusals;
        CHECK((made.error().code == TrapCode::LiveValueBytes || made.error().code == TrapCode::Handles));
    }
    CHECK(refusals > 1);
}

TEST_CASE("Streams.streamNewWithoutHandlesTraps")
{
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxHandles = 64;
    auto rig = EndsRig { options };
    auto& store = rig.store;
    auto const type = rig.elementOf("site", 0);
    // Each pair takes two handles of the root's table: the cap ends them.
    auto refused = std::optional<TrapCode> {};
    for ([[maybe_unused]] auto const pair: std::views::iota(0, 64))
        if (auto const made =
                isoline::component::runtime::streamNew(store, rig.root, WaitableKind::ReadableStream, type);
            !made)
        {
            refused = made.error().code;
            break;
        }
    CHECK(refused == TrapCode::Handles);
}

TEST_CASE("Streams.refusedForwardKeepsItsHandles")
{
    // A host on both sides of a forward traps ForwardHostToHost, checked before either handle goes, as a
    // refused drop keeps its handle: the root still holds both ends.
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const type = rig.elementOf("site", 0);
    // A pair whose end of @p hostSide the host takes; the root holds the other.
    auto const pairOfHost = [&](WaitableKind hostSide) {
        auto const made = store.ends().newPair(WaitableKind::ReadableStream, type, rig.root);
        REQUIRE(made.has_value());
        auto const hostReads = hostSide == WaitableKind::ReadableStream;
        auto const hostRef = hostReads ? made->first : made->second;
        auto* const host = store.ends().find(hostRef);
        auto* const guest = store.ends().find(hostReads ? made->second : made->first);
        host->release();
        REQUIRE(store.ends().attachHost(hostRef, std::make_shared<IdleEndpoint>(), store.completions()));
        guest->rekey(rig.root, rig.hold(WaitableEntry { .kind = guest->kind(), .waitable = guest }), type);
        return guest->index();
    };
    auto const readable = pairOfHost(WaitableKind::WritableStream);
    auto const writable = pairOfHost(WaitableKind::ReadableStream);
    auto const forwarded = isoline::component::runtime::forwardEnds(
        store, rig.root, WaitableKind::ReadableStream, type, readable, writable);
    REQUIRE_FALSE(forwarded.has_value());
    CHECK(forwarded.error().code == TrapCode::ForwardHostToHost);
    CHECK(store.instanceState(rig.root).handles.get(readable).has_value());
    CHECK(store.instanceState(rig.root).handles.get(writable).has_value());
}

TEST_CASE("Unwind.blockedReaderLeavesItsEndFirst")
{
    // A thread of W waits synchronously on a reader whose buffer lies in B's memory. It unwinds first, and
    // still finds its end and the copy; only then does the end go.
    isoline::fiber::testing::requireFiberBackends();
    auto const how = GENERATE(Release::Lockdown, Release::Teardown);
    auto rig = EndsRig {};
    auto& store = rig.store;
    auto const liveBytes = store.liveBytes();
    auto const pair = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    rig.copyThrough(*pair.reader, "b-site", CopyDirection::Read, 0, 4);

    auto copiesEnded = uint32_t { 0 };
    auto const probe = rig.pairOf(WaitableKind::ReadableStream, rig.elementOf("site", 0));
    EndsRig::probeCopy(*probe.writer, [&] { ++copiesEnded; });

    auto ended = std::optional<TrapCode> {};
    auto copiesEndedWhenUnwound = uint32_t { 99 };
    auto endsWhenUnwound = std::size_t { 0 };
    auto tasksWhenUnwound = std::size_t { 0 };
    rig.onMark = [&] {
        auto const event = pair.reader->waitForPendingEvent(*store.currentThread());
        if (!event)
            ended = event.error().code;
        endsWhenUnwound = store.ends().live();
        copiesEndedWhenUnwound = copiesEnded;
        tasksWhenUnwound = store.resources().tasks().size();
    };
    REQUIRE(call(store, rig.root, "start").result.has_value());
    CHECK_FALSE(ended.has_value());
    CHECK(store.scheduler().liveThreads() == 1);

    rig.release(how);
    CHECK(ended == TrapCode::Unwound);
    CHECK(endsWhenUnwound == 4);
    CHECK(copiesEndedWhenUnwound == 0);
    CHECK(copiesEnded == 1);
    CHECK(tasksWhenUnwound > 0);
    if (how == Release::Teardown)
    {
        CHECK(liveBytes->live() == 0);
        return;
    }
    CHECK(store.ends().live() == 0);
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("Streams.endsOfAFailedCallGoWithItsStore")
{
    // An end a call lifted, then lost because the call failed, is in no table. Each such failure locks the
    // store down, which destroys the end with the others. The own beside it is destroyed once, but for one
    // the host was passed: that is the host's (the API layer keeps it).
    struct FailedCall
    {
        std::string_view name;              ///< The export called with the two handles.
        bool isOwnValid;                    ///< Whether the second one names the own.
        std::optional<uint32_t> maxHandles; ///< The store's handle slots, if fewer than the default.
        std::optional<TrapCode> trap;       ///< What it traps; none for the host's failure.
    };
    auto const failed = GENERATE(
        // The value after the end does not lift.
        FailedCall {
            .name = "to-guest", .isOwnValid = false, .maxHandles = {}, .trap = TrapCode::UnknownHandle },
        FailedCall {
            .name = "to-host", .isOwnValid = false, .maxHandles = {}, .trap = TrapCode::UnknownHandle },
        // The callee's table has no room: the root's two slots are all the store's.
        FailedCall { .name = "to-guest", .isOwnValid = true, .maxHandles = 2, .trap = TrapCode::Handles },
        // The callee traps once it holds it, and the host fails once it was passed it.
        FailedCall { .name = "to-guest", .isOwnValid = true, .maxHandles = {}, .trap = TrapCode::Core },
        FailedCall { .name = "to-host", .isOwnValid = true, .maxHandles = {}, .trap = {} });
    CAPTURE(failed.name, failed.isOwnValid, failed.maxHandles.has_value());
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    if (failed.maxHandles)
        options.limits.maxHandles = *failed.maxHandles;
    auto rig = EndsRig { options };
    auto& store = rig.store;
    auto const liveBytes = store.liveBytes();
    auto const baseline = liveBytes->live();
    REQUIRE(call(store, rig.root, "keep").result.has_value()); // the own, at handle 1
    auto const type = rig.elementOf("site", 0);
    auto const made = store.ends().newPair(WaitableKind::ReadableStream, type, rig.root);
    REQUIRE(made.has_value());
    auto* const reader = store.ends().find(made->first);
    auto const stream = rig.hold(WaitableEntry { .kind = WaitableKind::ReadableStream, .waitable = reader });
    reader->rekey(rig.root, stream, type);

    auto const outcome = rig.callWithHandles(failed.name, stream, failed.isOwnValid ? 1 : 99);
    REQUIRE_FALSE(outcome.result.has_value());
    if (failed.trap)
        CHECK(trapCodeOf(outcome) == *failed.trap);
    else
        CHECK(std::get<isoline::api::HostFailure>(outcome.result.error()) == embedderFailure());
    CHECK(rig.received.has_value() == !failed.trap.has_value());
    CHECK(store.state() == StoreState::LockedDown);
    CHECK(store.ends().live() == 0);
    CHECK(store.ends().find(made->first) == nullptr);
    CHECK(store.resources().budget().used() == 0);
    CHECK(liveBytes->live() == baseline);
    rig.harness.store.reset();
    auto const destroyed = rig.received ? std::vector<uint32_t> {} : std::vector<uint32_t> { MadeRep };
    CHECK(rig.destructor->destroyed == destroyed);
}

TEST_CASE("Streams.aFullStoreRefusesAPair")
{
    // The ends are charged to the store's live value bytes: past them no pair is made, the store stays live,
    // and a pair dropped makes room for another. A lockdown gives all of it back.
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxLiveValueBytes = uint64_t { 1 } << 16U;
    auto rig = EndsRig { options };
    auto& store = rig.store;
    auto const baseline = store.liveBytes()->live();
    auto const type = rig.elementOf("site", 0);
    auto const room = (options.limits.maxLiveValueBytes - baseline) / (2 * EndBytes);
    auto pairs = std::vector<std::pair<EndValue, EndValue>> {};
    while (pairs.size() <= room)
    {
        auto const made = store.ends().newPair(WaitableKind::ReadableStream, type, rig.root);
        if (!made)
        {
            CHECK(made.error().code == TrapCode::LiveValueBytes);
            break;
        }
        pairs.push_back(*made);
    }
    CHECK(pairs.size() == room);
    CHECK(store.ends().live() == 2 * room);
    CHECK(store.state() == StoreState::Live);

    REQUIRE(End::forward(*store.ends().find(pairs.back().first), *store.ends().find(pairs.back().second))
                .has_value());
    REQUIRE(store.ends().newPair(WaitableKind::ReadableStream, type, rig.root).has_value());
    CHECK(store.ends().storageBytes() > 0);
    rig.release(Release::Lockdown);
    CHECK(store.ends().live() == 0);
    CHECK(store.ends().storageBytes() == 0);
    CHECK(store.liveBytes()->live() == baseline);
    CHECK(std::ranges::all_of(pairs, [&](auto const& pair) {
        return store.ends().find(pair.first) == nullptr && store.ends().find(pair.second) == nullptr;
    }));
}
