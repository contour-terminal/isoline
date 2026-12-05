// SPDX-License-Identifier: Apache-2.0
#include "ObjectFuzzTargets.hpp"

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <format>
#include <memory_resource>
#include <ranges>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/Sections.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::fuzz::objects
{

namespace
{

    /// The sample modules: the first is the fixture's, which the payload mode checks against. They cover
    /// calls, an import, a memory, a table and a jump table, and a module with none of them.
    constexpr auto Modules = std::to_array<std::string_view>({
        R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (memory 1) (table 2 funcref)
  (type $t (func (param i32) (result i32)))
  (elem (i32.const 0) $load $load)
  (func $load (type $t) (i32.load (local.get 0)))
  (func $store (param i32 i32) (i32.store (local.get 0) (local.get 1)))
  (func $call (param i32) (result i32) (call $host (call_indirect (type $t) (local.get 0) (i32.const 1))))
  (func $switch (param i32) (result i32)
    (block $b (block $a (br_table $a $b (local.get 0))) (return (i32.const 10))) (i32.const 20))
))",
        R"((module))",
        R"((module (func (export "id") (param i64) (result i64) (local.get 0))))",
    });

    /// The fixed key's secret: every byte this.
    constexpr auto KeyFill = std::byte { 0x5A };

    /// The cap of the limits below: the payload's, the object's.
    constexpr auto Limit = uint64_t { MaxInputBytes };

    [[nodiscard]] cache::ObjectLimits objectLimits() noexcept
    {
        return cache::ObjectLimits { .maxObjectBytes = Limit };
    }

    [[nodiscard]] object::PayloadLimits payloadLimits() noexcept
    {
        return object::PayloadLimits { .maxPayloadBytes = Limit };
    }

    [[nodiscard]] std::vector<std::byte> bytesOf(std::span<std::byte const> input)
    {
        return { input.begin(), input.end() };
    }

    /// The binary of @p wat, and its validated module.
    struct Sample
    {
        std::vector<std::byte> bytes;
        std::shared_ptr<validate::ValidatedModule const> module;
    };

    [[nodiscard]] Sample sampleOf(std::string_view wat)
    {
        auto bytes = text::compileText(wat, text::TextLimits {});
        Require(bytes.has_value());
        auto loaded = validate::ValidatedModule::load(*bytes, FeatureSet::all(), binary::DecodeLimits {});
        Require(loaded.has_value());
        return Sample { .bytes = std::move(*bytes), .module = std::move(*loaded) };
    }

    /// The code of @p module compiled for @p config.
    [[nodiscard]] compiler::CompiledCode compiledCode(validate::ValidatedModule const& module,
                                                      compiler::CompileConfig const& config)
    {
        auto const target = compiler::machine::createTarget(config.target);
        Require(target.has_value());
        auto arena = runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
        auto const cancellation = compiler::CompileCancellation {};
        auto code = compiler::Compiler { config, **target, arena, cancellation }.compile(module);
        Require(code.has_value());
        return std::move(*code);
    }

    /// Mode 0: verifyObject() under the fixed key. A verified object must not be torn, and must fit within
    /// its limits.
    [[nodiscard]] std::expected<void, std::string> runVerifyObject(ObjectFixture const& fixture,
                                                                   std::span<std::byte const> input)
    {
        auto const verified = cache::verifyObject(fixture.key, bytesOf(input), objectLimits());
        if (!verified)
            return {};
        if (cache::isTorn(verified->bytes()))
            return std::unexpected { "verifyObject accepted an object whose lengths do not sum to its size" };
        if (!cache::fitsWithin(*verified, objectLimits()))
            return std::unexpected { "verifyObject accepted an object beyond its own limits" };
        return {};
    }

    /// Mode 1: Task 12 part B loads the envelope here; until Engine::loadPrecompiled exists it does nothing.
    [[nodiscard]] std::expected<void, std::string> runLoadPrecompiled(ObjectFixture const& /*fixture*/,
                                                                      std::span<std::byte const> /*input*/)
    {
        return {};
    }

    /// Mode 2: decodePayload() under the fixture's configuration, then checkStructure() of what decoded.
    [[nodiscard]] std::expected<void, std::string> runDecodePayload(ObjectFixture const& fixture,
                                                                    std::span<std::byte const> input)
    {
        auto const decoded = object::decodePayload(input, fixture.config, payloadLimits());
        if (decoded)
            std::ignore = object::checkStructure(decoded->code, *fixture.module, fixture.config.target);
        return {};
    }

    constexpr auto Rows = std::to_array<ObjectModeRow>({
        { .mode = ObjectMode::VerifyObject, .name = "verify-object", .run = &runVerifyObject },
        { .mode = ObjectMode::LoadPrecompiled, .name = "load-precompiled", .run = &runLoadPrecompiled },
        { .mode = ObjectMode::DecodePayload, .name = "decode-payload", .run = &runDecodePayload },
    });

    static_assert(meta::rowsAtEnumeratorIndex<LastObjectMode>(Rows, &ObjectModeRow::mode),
                  "ObjectModes must hold one row per ObjectMode, at the index of its enumerator");

    [[nodiscard]] ObjectSeed seedOf(std::string name, ObjectMode mode, std::span<std::byte const> body)
    {
        auto bytes = std::vector<std::byte> { static_cast<std::byte>(mode) };
        bytes.insert(bytes.end(), body.begin(), body.end());
        return ObjectSeed { .name = std::move(name), .bytes = std::move(bytes) };
    }

} // namespace

ObjectFixture makeObjectFixture()
{
    auto secret = std::array<std::byte, cache::MacKey::Bytes> {};
    secret.fill(KeyFill);
    auto key = cache::MacKey::fromBytes(secret);
    Require(key.has_value());
    auto sample = sampleOf(Modules[0]);
    auto const config = compiler::CompileConfig {
        compiler::machine::TargetDescription { .architecture = compiler::machine::Architecture::X64,
                                               .abi = compiler::machine::OperatingSystemAbi::SystemV },
        runtime::ExecutionMode::Deterministic,
        compiler::SpectreGuard::Enabled,
    };
    return ObjectFixture { .key = std::move(*key),
                           .module = std::move(sample.module),
                           .moduleBytes = std::move(sample.bytes),
                           .config = config };
}

std::span<ObjectModeRow const> objectModes() noexcept
{
    return Rows;
}

std::expected<void, std::string> runObject(ObjectFixture const& fixture, std::span<std::byte const> input)
{
    if (input.empty())
        return {};
    auto const index = std::to_integer<std::size_t>(input.front());
    if (index >= Rows.size())
        return {};
    auto const& row = Rows[index];
    auto verdict = row.run(fixture, input.subspan(1));
    if (!verdict)
        return std::unexpected { std::format("mode {} ({}): {}", index, row.name, verdict.error()) };
    return {};
}

std::expected<void, std::string> runObjectOnSharedFixture(std::span<std::byte const> input)
{
    static auto const fixture = makeObjectFixture();
    return runObject(fixture, input);
}

std::vector<ObjectSeed> objectSeeds(ObjectFixture const& fixture)
{
    auto seeds = std::vector<ObjectSeed> {};
    auto const identity = api::identityOf(api::IdentityInputs {
        .engine = api::ExecutionEngine::Compiled,
        .mode = fixture.config.mode,
        .target = fixture.config.target,
    });
    for (auto const [index, wat]: core::views::enumerate(Modules))
    {
        auto const sample = sampleOf(wat);
        auto const moduleHash = cache::hashModule(sample.bytes);
        auto payload = object::encodePayload(compiledCode(*sample.module, fixture.config), moduleHash);
        seeds.push_back(seedOf(std::format("payload-{}", index), ObjectMode::DecodePayload, payload));
        auto const sealed =
            cache::sealObject(fixture.key,
                              cache::ObjectContents { .source = cache::CoreModuleSource { moduleHash },
                                                      .identity = identity,
                                                      .moduleBytes = sample.bytes,
                                                      .payload = std::move(payload) });
        seeds.push_back(seedOf(std::format("object-{}", index), ObjectMode::VerifyObject, sealed.bytes()));
    }
    return seeds;
}

} // namespace isoline::fuzz::objects
