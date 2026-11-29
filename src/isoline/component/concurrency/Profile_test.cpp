// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/concurrency/Profile.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimits;
using isoline::component::binary::CanonBuiltin;
using isoline::component::binary::CanonBuiltinTable;
using isoline::component::concurrency::blockingRow;
using isoline::component::concurrency::BlockingTable;
using isoline::component::concurrency::ConcurrencyDemand;
using isoline::component::concurrency::ConcurrencyProfile;
using isoline::component::concurrency::demandOf;
using isoline::component::concurrency::ImportConcurrency;
using isoline::component::concurrency::ImportLowering;
using isoline::component::concurrency::MayBlock;
using isoline::component::concurrency::profileOf;
using isoline::component::validate::ValidatedComponent;

namespace
{

/// WASI 0.3's features, with 🚝 for the synchronous copies and the async cancels, and 🚟 for stackful lifts.
constexpr auto Features = ComponentFeatureSet::wasi03()
                              .with(ComponentFeature::MoreAsyncBuiltins)
                              .with(ComponentFeature::StackfulAsync);

/// The component @p source gives as text, validated under Features; it must validate.
[[nodiscard]] std::shared_ptr<ValidatedComponent const> validated(std::string_view source)
{
    auto const bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    REQUIRE(bytes.has_value());
    auto pool = isoline::component::binary::decodeComponent(*bytes, Features, ComponentLimits {});
    REQUIRE(pool.has_value());
    auto coreModules = isoline::component::validate::testing::CoreModuleValidator {};
    auto result = isoline::component::validate::validateComponent(
        std::move(*pool), Features, ComponentLimits {}, coreModules);
    if (!result)
        UNSCOPED_INFO(isoline::component::validate::specMessage(result.error()));
    REQUIRE(result.has_value());
    return *result;
}

/// The profile of @p source with every import resolved as @p imports says.
[[nodiscard]] ConcurrencyProfile profileWith(std::string_view source,
                                             std::vector<ImportConcurrency> const& imports)
{
    return profileOf(*validated(source), imports);
}

/// The profile of @p source, whose imports are all synchronous host functions.
[[nodiscard]] ConcurrencyProfile profileAlone(std::string_view source)
{
    auto const component = validated(source);
    auto const demand = demandOf(*component);
    auto const imports = std::vector(demand.imports.size(), ImportConcurrency::Synchronous);
    return profileOf(demand, imports);
}

/// A component defining each of @p canons (a `canon` form's tail each) as a core function, beside a memory
/// `$memory`, `(stream u8)` `$s` and `(future u32)` `$fu`.
[[nodiscard]] std::string definingAll(std::initializer_list<std::string_view> canons)
{
    auto definitions = std::string {};
    for (auto const canon: canons)
        definitions += std::format("  (core func (canon {}))\n", canon);
    return std::format(R"((component
  (type $s (stream u8))
  (type $fu (future u32))
  (core module $libc (memory (export "memory") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "memory" (core memory $memory))
{})
)",
                       definitions);
}

/// A component importing "f" as a function of @p type and lowering it with @p options.
[[nodiscard]] std::string lowering(std::string_view type, std::string_view options)
{
    return std::format(R"((component
  (import "f" (func $f {}))
  (core module $libc (memory (export "memory") 1))
  (core instance $libc (instantiate $libc))
  (core func (canon lower (func $f) {})))
)",
                       type,
                       options);
}

/// A component lifting a core function as a function of @p type with @p options, beside a callback.
[[nodiscard]] std::string lifting(std::string_view type, std::string_view coreType, std::string_view options)
{
    return std::format(R"((component
  (core module $m
    (memory (export "memory") 1)
    (func (export "callback") (param i32 i32 i32) (result i32) unreachable)
    (func (export "foo") {} unreachable))
  (core instance $i (instantiate $m))
  (func (export "foo") {} (canon lift (core func $i "foo") {})))
)",
                       coreType,
                       type,
                       options);
}

} // namespace

TEST_CASE("Profile.tableCoversEveryBuiltin")
{
    CHECK(BlockingTable.size() == CanonBuiltinTable.size() - 2);
    for (auto const& row: CanonBuiltinTable)
    {
        if (row.builtin == CanonBuiltin::Lift || row.builtin == CanonBuiltin::Lower)
            continue;
        INFO(row.text);
        CHECK(blockingRow(row.builtin).builtin == row.builtin);
        // A built-in with an `async` to give blocks without it; P11's built-ins never block.
        auto const takesAsync =
            std::ranges::contains(row.shape, isoline::component::binary::Immediate::Async)
            || row.builtin == CanonBuiltin::StreamRead || row.builtin == CanonBuiltin::StreamWrite
            || row.builtin == CanonBuiltin::FutureRead || row.builtin == CanonBuiltin::FutureWrite;
        CHECK((blockingRow(row.builtin).mayBlock == MayBlock::WithoutAsyncOption) == takesAsync);
        if (!row.gate)
            CHECK(blockingRow(row.builtin).mayBlock == MayBlock::Never);
    }
    CHECK(blockingRow(CanonBuiltin::WaitableSetWait).mayBlock == MayBlock::Always);
    CHECK(blockingRow(CanonBuiltin::WaitableSetPoll).mayBlock == MayBlock::Never);
    CHECK(blockingRow(CanonBuiltin::StreamRead).mayBlock == MayBlock::WithoutAsyncOption);
    CHECK(blockingRow(CanonBuiltin::ThreadYield).mayBlock == MayBlock::Always);
}

TEST_CASE("Profile.p11ComponentsAreSynchronous")
{
    // Synchronous lifts and lowers, and the resource built-ins, run on P11's runtime.
    auto const resources = R"((component
  (type $r (resource (rep i32)))
  (core func (canon resource.new $r))
  (core func (canon resource.drop $r))
  (core func (canon resource.rep $r)))
)";
    CHECK(profileAlone(resources) == ConcurrencyProfile::Synchronous);
    CHECK(profileAlone(lifting("(param \"p1\" u32) (result u32)", "(param i32) (result i32)", ""))
          == ConcurrencyProfile::Synchronous);
    auto const lowered = lowering("(param \"a\" u32) (result u32)", "");
    CHECK(profileWith(lowered, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Synchronous);
    auto const demand = demandOf(*validated(lowered));
    CHECK(demand
          == ConcurrencyDemand { .definitions = ConcurrencyProfile::Synchronous,
                                 .imports = { ImportLowering::Synchronous },
                                 .untraced = ImportLowering::NotLowered });
    // An empty component imports nothing.
    CHECK(profileWith("(component)", {}) == ConcurrencyProfile::Synchronous);
}

TEST_CASE("Profile.callbackWithAsyncLowersIsStackless")
{
    // The callback ABI with async lowers and the built-ins that never wait suspends no core code.
    auto const callback = std::format(R"((component
  (import "f" (func $f async (param "a" u32) (result u32)))
  (core module $m
    (memory (export "memory") 1)
    (func (export "callback") (param i32 i32 i32) (result i32) unreachable)
    (func (export "foo") (param i32) (result i32) unreachable))
  (core instance $i (instantiate $m))
  (alias core export $i "memory" (core memory $memory))
  (core func (canon lower (func $f) async (memory $memory)))
  (core func (canon task.return (result u32)))
  (core func (canon waitable-set.new))
  (core func (canon waitable-set.poll (memory $memory)))
  (core func (canon waitable.join))
  (core func (canon waitable-set.drop))
  (core func (canon subtask.drop))
  (core func (canon thread.yield))
  (func (export "foo") async (param "p1" u32) (result u32)
    (canon lift (core func $i "foo") async (callback (core func $i "callback")))))
)");
    // thread.yield always blocks: without it the component is Stackless.
    auto withoutYield = callback;
    withoutYield.erase(withoutYield.find("  (core func (canon thread.yield))\n"),
                       std::string_view { "  (core func (canon thread.yield))\n" }.size());
    CHECK(profileWith(withoutYield, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Stackless);
    // An asynchronous host function lowered `async` keeps it Stackless.
    CHECK(profileWith(withoutYield, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackless);
    CHECK(profileWith(callback, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Stackful);
    // A synchronous lift of an async type, and the copies and cancels called `async`, need no fiber.
    CHECK(profileAlone(lifting("async (param \"p1\" u32) (result u32)", "(param i32) (result i32)", ""))
          == ConcurrencyProfile::Stackless);
    CHECK(profileAlone(definingAll({ "stream.new $s",
                                     "stream.read $s async (memory $memory)",
                                     "stream.write $s async (memory $memory)",
                                     "stream.cancel-read $s async",
                                     "future.read $fu async (memory $memory)",
                                     "future.cancel-write $fu async",
                                     "subtask.cancel async",
                                     "backpressure.inc",
                                     "context.get i32 0" }))
          == ConcurrencyProfile::Stackless);
}

TEST_CASE("Profile.syncLowerOfAsyncTypeIsStackful")
{
    // A synchronous lower of an async-typed function waits for it inside core code.
    auto const syncLower = lowering("async (param \"a\" u32) (result u32)", "");
    CHECK(profileWith(syncLower, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Stackful);
    CHECK(profileWith(lowering("async (param \"a\" u32) (result u32)",
                               "async (memory (core memory $libc \"memory\"))"),
                      { ImportConcurrency::Synchronous })
          == ConcurrencyProfile::Stackless);
    // So does every other blocking point: a stackful lift, a wait, and a copy or cancel without `async`.
    CHECK(profileAlone(lifting("async (param \"p1\" u32) (result u32)", "(param i32)", "async"))
          == ConcurrencyProfile::Stackful);
    for (auto const* blocking: { "waitable-set.wait (memory $memory)",
                                 "stream.read $s (memory $memory)",
                                 "future.write $fu (memory $memory)",
                                 "stream.cancel-read $s",
                                 "subtask.cancel",
                                 "thread.yield" })
    {
        INFO(blocking);
        CHECK(profileAlone(definingAll({ blocking })) == ConcurrencyProfile::Stackful);
    }
    // Inside a nested component too, though the root never instantiates it.
    auto const nested = R"((component
  (component
    (import "f" (func $f async (param "a" u32) (result u32)))
    (core func (canon lower (func $f)))))
)";
    CHECK(profileAlone(nested) == ConcurrencyProfile::Stackful);
}

TEST_CASE("Profile.asyncHostImportLoweredSyncIsStackful")
{
    // A synchronous lower of a synchronous type waits when its host function may suspend.
    auto const syncLower = lowering("(param \"a\" u32) (result u32)", "");
    CHECK(profileWith(syncLower, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Synchronous);
    CHECK(profileWith(syncLower, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackful);
    // An asynchronous host function that is never lowered still needs the concurrency runtime.
    CHECK(profileWith(R"((component (import "f" (func))))", { ImportConcurrency::Asynchronous })
          == ConcurrencyProfile::Stackless);

    // A function of an imported instance is that import's; another import's asyncness does not matter.
    auto const instance = R"((component
  (import "g" (func $g))
  (import "i" (instance $i (export "f" (func))))
  (alias export $i "f" (func $f))
  (core func (canon lower (func $f))))
)";
    CHECK(demandOf(*validated(instance)).imports
          == std::vector { ImportLowering::NotLowered, ImportLowering::Synchronous });
    CHECK(profileWith(instance, { ImportConcurrency::Asynchronous, ImportConcurrency::Synchronous })
          == ConcurrencyProfile::Stackless);
    CHECK(profileWith(instance, { ImportConcurrency::Synchronous, ImportConcurrency::Asynchronous })
          == ConcurrencyProfile::Stackful);
    // So is an export of the import, re-exported first.
    auto const reexported = R"((component
  (import "f" (func $f))
  (export "e" (func $f))
  (core func (canon lower (func 1))))
)";
    CHECK(profileWith(reexported, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackful);

    // A nested component's import may be any of the root's: a synchronous lowering of it is Stackful as
    // soon as one root import is asynchronous.
    auto const nested = R"((component
  (import "f" (func $f))
  (component $c
    (import "g" (func $g))
    (core func (canon lower (func $g))))
  (instance (instantiate $c (with "g" (func $f)))))
)";
    CHECK(demandOf(*validated(nested)).untraced == ImportLowering::Synchronous);
    CHECK(profileWith(nested, { ImportConcurrency::Synchronous }) == ConcurrencyProfile::Synchronous);
    CHECK(profileWith(nested, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackful);
    // An export of an instance the root instantiates is untraced too: the child may pass its import on.
    auto const instantiated = R"((component
  (import "f" (func $f))
  (component $c
    (import "g" (func $g))
    (export "h" (func $g)))
  (instance $i (instantiate $c (with "g" (func $f))))
  (alias export $i "h" (func $h))
  (core func (canon lower (func $h))))
)";
    CHECK(demandOf(*validated(instantiated)).untraced == ImportLowering::Synchronous);
    CHECK(profileWith(instantiated, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackful);
    // A lifted function is the component's own: lowering it synchronously waits for no host.
    auto const lifted = R"((component
  (import "f" (func $f))
  (core module $m (func (export "foo")))
  (core instance $i (instantiate $m))
  (func $foo (canon lift (core func $i "foo")))
  (core func (canon lower (func $foo))))
)";
    CHECK(profileWith(lifted, { ImportConcurrency::Asynchronous }) == ConcurrencyProfile::Stackless);
}
