// SPDX-License-Identifier: Apache-2.0
#include "ObjectFuzzTargets.hpp"

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <format>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/testing/FixedKey.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/Sections.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::fuzz::objects
{

namespace
{

    /// The context slot imports of the sample module that has some.
    constexpr auto SlotImports = std::to_array<runtime::ContextSlotImport>({
        { .function = 0,
          .access = { .direction = runtime::ContextSlotDirection::Get,
                      .width = runtime::ContextSlotWidth::Bits32,
                      .slot = 0 } },
        { .function = 1,
          .access = { .direction = runtime::ContextSlotDirection::Set,
                      .width = runtime::ContextSlotWidth::Bits32,
                      .slot = 0 } },
    });

    /// A sample module, and the context slot imports it is compiled for.
    struct ModuleRow
    {
        std::string_view wat;
        std::span<runtime::ContextSlotImport const> contextSlots {};
    };

    /// The sample modules: the first is the fixture's, which the payload mode checks against. They cover
    /// calls, an import, a memory, a table and a jump table, a module with none of them, and context slot
    /// imports.
    constexpr auto Modules = std::to_array<ModuleRow>({
        { .wat = R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (memory 1) (table 2 funcref)
  (type $t (func (param i32) (result i32)))
  (elem (i32.const 0) $load $load)
  (func $load (type $t) (i32.load (local.get 0)))
  (func $store (param i32 i32) (i32.store (local.get 0) (local.get 1)))
  (func $call (param i32) (result i32) (call $host (call_indirect (type $t) (local.get 0) (i32.const 1))))
  (func $switch (param i32) (result i32)
    (block $b (block $a (br_table $a $b (local.get 0))) (return (i32.const 10))) (i32.const 20))
))" },
        { .wat = R"((module))" },
        { .wat = R"((module (func (export "id") (param i64) (result i64) (local.get 0))))" },
        { .wat = R"((module
  (import "env" "get" (func (result i32)))
  (import "env" "set" (func (param i32)))
  (func (export "run") (result i32)
    (call 1 (i32.add (call 0) (i32.const 1)))
    (call 0))))",
          .contextSlots = SlotImports },
    });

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

    /// The source of the core module @p moduleHash names, compiled for @p contextSlots.
    [[nodiscard]] cache::CoreModuleSource sourceOf(cache::Digest const& moduleHash,
                                                   std::span<runtime::ContextSlotImport const> contextSlots)
    {
        return cache::CoreModuleSource { .moduleHash = moduleHash,
                                         .contextSlots = { contextSlots.begin(), contextSlots.end() } };
    }

    /// The code of @p module compiled for @p config and @p contextSlots.
    [[nodiscard]] compiler::CompiledCode compiledCode(
        validate::ValidatedModule const& module,
        std::span<runtime::ContextSlotImport const> contextSlots,
        compiler::CompileConfig const& config)
    {
        auto const target = compiler::machine::createTarget(config.target);
        Require(target.has_value());
        auto arena = runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
        auto const cancellation = compiler::CompileCancellation {};
        auto code =
            compiler::Compiler { config, **target, arena, cancellation }.compile(module, contextSlots);
        Require(code.has_value());
        return std::move(*code);
    }

    /// Mode 0: verifyObject() under the fixed key (verifyStageOf()).
    [[nodiscard]] std::expected<void, std::string> runVerifyObject(ObjectFixture const& fixture,
                                                                   std::span<std::byte const> input)
    {
        auto const stage = verifyStageOf(fixture, input);
        if (!stage)
            return std::unexpected { stage.error() };
        return {};
    }

    /// Mode 1: the envelope, spliced to the engine's identity, re-sealed and loaded (loadSpliced()).
    [[nodiscard]] std::expected<void, std::string> runLoadPrecompiled(ObjectFixture const& fixture,
                                                                      std::span<std::byte const> input)
    {
        auto const loaded = loadSpliced(fixture, input);
        if (!loaded)
            return std::unexpected { loaded.error() };
        return {};
    }

    /// Mode 2: decodePayload() under each of the fixture's configurations, then checkStructure() of what
    /// decoded (payloadStageOf()).
    [[nodiscard]] std::expected<void, std::string> runDecodePayload(ObjectFixture const& fixture,
                                                                    std::span<std::byte const> input)
    {
        auto const stage = payloadStageOf(fixture, input);
        if (!stage)
            return std::unexpected { stage.error() };
        return {};
    }

    constexpr auto Rows = std::to_array<ObjectModeRow>({
        { .mode = ObjectMode::VerifyObject, .name = "verify-object", .run = &runVerifyObject },
        { .mode = ObjectMode::LoadPrecompiled, .name = "load-precompiled", .run = &runLoadPrecompiled },
        { .mode = ObjectMode::DecodePayload, .name = "decode-payload", .run = &runDecodePayload },
    });

    static_assert(meta::rowsAtEnumeratorIndex<LastObjectMode>(Rows, &ObjectModeRow::mode),
                  "ObjectModes must hold one row per ObjectMode, at the index of its enumerator");

    /// @return How a seed's name spells @p architecture.
    [[nodiscard]] constexpr std::string_view architectureLabel(
        compiler::machine::Architecture architecture) noexcept
    {
        using compiler::machine::Architecture;
        switch (architecture)
        {
            case Architecture::X64: return "x64";
            case Architecture::Arm64: return "arm64";
        }
        return "unknown";
    }

    /// A sealed copy of the code that is heap memory.
    class RecordedCode final: public execution::ISealedCode
    {
      public:
        RecordedCode(std::span<std::byte const> code, execution::BranchTargetState branchTargets):
            _code { code.begin(), code.end() }, _branchTargets { branchTargets }
        {
        }

        [[nodiscard]] std::span<std::byte const> code() const noexcept override { return _code; }

        [[nodiscard]] execution::BranchTargetState branchTargets() const noexcept override
        {
            return _branchTargets;
        }

        void synchronizeThisThread() const noexcept override {}

      private:
        std::vector<std::byte> _code;                ///< The copy.
        execution::BranchTargetState _branchTargets; ///< What the request asked for.
    };

    /// One section of a payload as the wire frames it: its id and its body.
    struct FramedSection
    {
        uint8_t id = 0;
        std::vector<std::byte> body;
    };

    /// Reads a LEB128 u32 at @p position, which it moves past it.
    /// @return The value; none when the bytes end first or it is longer than five bytes or beyond 32 bits.
    [[nodiscard]] std::optional<uint32_t> readLeb(std::span<std::byte const> bytes, std::size_t& position)
    {
        auto value = uint64_t { 0 };
        for (auto const shift: std::views::iota(0U, 5U))
        {
            if (position >= bytes.size())
                return std::nullopt;
            auto const byte = std::to_integer<uint8_t>(bytes[position++]);
            value |= uint64_t { byte & 0x7FU } << (7U * shift);
            if ((byte & 0x80U) == 0)
            {
                if (value > std::numeric_limits<uint32_t>::max())
                    return std::nullopt;
                return static_cast<uint32_t>(value);
            }
        }
        return std::nullopt;
    }

    void writeLeb(std::vector<std::byte>& out, uint32_t value)
    {
        do
        {
            auto byte = static_cast<uint8_t>(value & 0x7FU);
            value >>= 7U;
            if (value != 0)
                byte |= 0x80U;
            out.push_back(static_cast<std::byte>(byte));
        } while (value != 0);
    }

    /// @return The sections of @p payload, in order; none when its framing does not read (a count, then id,
    ///         length and body each, and nothing after).
    [[nodiscard]] std::optional<std::vector<FramedSection>> framedSectionsOf(
        std::span<std::byte const> payload)
    {
        auto position = std::size_t { 0 };
        auto const count = readLeb(payload, position);
        if (!count || *count > payload.size())
            return std::nullopt;
        auto sections = std::vector<FramedSection> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, *count))
        {
            if (position >= payload.size())
                return std::nullopt;
            auto const id = std::to_integer<uint8_t>(payload[position++]);
            auto const length = readLeb(payload, position);
            if (!length || *length > payload.size() - position)
                return std::nullopt;
            auto const body = payload.subspan(position, *length);
            sections.push_back({ .id = id, .body = { body.begin(), body.end() } });
            position += *length;
        }
        if (position != payload.size())
            return std::nullopt;
        return sections;
    }

    /// @return Whether @p section is the module hash, which a payload mutation leaves alone: a changed hash
    /// is
    ///         refused before the code is checked. A module mutation rewrites it with the module's new hash.
    [[nodiscard]] bool isModuleHash(FramedSection const& section) noexcept
    {
        return section.id == static_cast<uint8_t>(object::SectionId::ModuleHash);
    }

    /// Mutates @p bytes in place, which may grow by @p room.
    void mutateBuffer(std::vector<std::byte>& bytes, std::size_t room, ByteMutator mutate)
    {
        auto const size = bytes.size();
        auto const capacity = size + room;
        bytes.resize(std::max<std::size_t>(capacity, 1));
        auto const mutated = mutate(reinterpret_cast<std::uint8_t*>(bytes.data()), size, capacity);
        bytes.resize(std::min(mutated, capacity));
    }

    /// @return @p sections framed as a payload: their count, then each one's id, length and body.
    [[nodiscard]] std::vector<std::byte> framedPayload(std::span<FramedSection const> sections)
    {
        auto out = std::vector<std::byte> {};
        writeLeb(out, static_cast<uint32_t>(sections.size()));
        for (auto const& section: sections)
        {
            out.push_back(static_cast<std::byte>(section.id));
            writeLeb(out, static_cast<uint32_t>(section.body.size()));
            out.insert(out.end(), section.body.begin(), section.body.end());
        }
        return out;
    }

    /// Mutates one section's body of @p payload and frames it again, so that the framing, which every
    /// byte-level mutation breaks first, still reads and the mutation reaches the section's decoder.
    /// @param payload The payload's bytes.
    /// @param room How many bytes the payload may grow by.
    /// @param seed Chooses the section.
    /// @param mutate What mutates the bytes.
    /// @return The new payload; @p payload mutated whole as bytes when its framing does not read.
    [[nodiscard]] std::vector<std::byte> mutatedPayload(std::span<std::byte const> payload,
                                                        std::size_t room,
                                                        unsigned seed,
                                                        ByteMutator mutate)
    {
        auto sections = framedSectionsOf(payload);
        auto candidates = std::vector<FramedSection*> {};
        if (sections)
            for (auto& section: *sections)
                if (!isModuleHash(section))
                    candidates.push_back(&section);
        if (candidates.empty())
        {
            auto whole = std::vector<std::byte> { payload.begin(), payload.end() };
            mutateBuffer(whole, room, mutate);
            return whole;
        }
        mutateBuffer(
            candidates[(seed / PlainMutationPeriod / GrowthPeriod) % candidates.size()]->body, room, mutate);
        return framedPayload(*sections);
    }

    /// An object's contents after a module mutation: the module, the source naming it and the payload whose
    /// module-hash section names it too.
    struct MutatedModule
    {
        cache::ModuleSource source;
        std::vector<std::byte> moduleBytes;
        std::vector<std::byte> payload;
    };

    /// Mutates the module of @p view and fixes up what names it: the object's source and the payload's
    /// module-hash section both become the new module's hash. Without it the trusted channel refuses the
    /// mutant (its source no longer names its module), and a payload naming another module is refused
    /// before its code is checked; with it, the loader checks code against a module other than the one it was
    /// compiled from, which is where checkStructure()'s cross-checks of code against module bite.
    /// @param view The object.
    /// @param room How many bytes the module may grow by.
    /// @param mutate What mutates the bytes.
    /// @return The mutant; none for an object that is not a core module with bytes of its own, whose payload
    ///         framing does not read or has no module-hash section, or whose mutated module is empty.
    [[nodiscard]] std::optional<MutatedModule> mutatedModule(cache::ObjectView const& view,
                                                             std::size_t room,
                                                             ByteMutator mutate)
    {
        auto const* const core = std::get_if<cache::CoreModuleSource>(&view.source);
        if (core == nullptr || view.moduleBytes.empty())
            return std::nullopt;
        auto sections = framedSectionsOf(view.payload);
        if (!sections)
            return std::nullopt;
        auto const hashSection = std::ranges::find_if(*sections, &isModuleHash);
        if (hashSection == sections->end())
            return std::nullopt;
        auto moduleBytes = std::vector<std::byte> { view.moduleBytes.begin(), view.moduleBytes.end() };
        mutateBuffer(moduleBytes, room, mutate);
        if (moduleBytes.empty())
            return std::nullopt;
        auto const hash = cache::hashModule(moduleBytes);
        hashSection->body.assign(hash.begin(), hash.end());
        return MutatedModule { .source = sourceOf(hash, core->contextSlots),
                               .moduleBytes = std::move(moduleBytes),
                               .payload = framedPayload(*sections) };
    }

    [[nodiscard]] ObjectSeed seedOf(std::string name, ObjectMode mode, std::span<std::byte const> body)
    {
        auto bytes = std::vector<std::byte> { static_cast<std::byte>(mode) };
        bytes.insert(bytes.end(), body.begin(), body.end());
        return ObjectSeed { .name = std::move(name), .bytes = std::move(bytes) };
    }

} // namespace

std::expected<std::unique_ptr<execution::ISealedCode>, execution::CodeMemoryError> RecordingCodeMemory::seal(
    execution::SealRequest const& request)
{
    _seals.fetch_add(1, std::memory_order_relaxed);
    return std::make_unique<RecordedCode>(request.code,
                                          request.branchTargets == execution::BranchTargetEnforcement::None
                                              ? execution::BranchTargetState::NotRequested
                                              : execution::BranchTargetState::Enforced);
}

ObjectFixture makeObjectFixture()
{
    auto sample = sampleOf(Modules[0].wat);
    auto configs = std::vector<compiler::CompileConfig> {};
    for (auto const architecture:
         { compiler::machine::Architecture::X64, compiler::machine::Architecture::Arm64 })
        configs.emplace_back(
            compiler::machine::TargetDescription { .architecture = architecture,
                                                   .abi = compiler::machine::OperatingSystemAbi::SystemV },
            runtime::ExecutionMode::Deterministic,
            compiler::SpectreGuard::Enabled);
    auto memory = std::make_shared<RecordingCodeMemory>();
    auto engine = std::shared_ptr<api::Engine const> {};
    if (api::bestExecutionEngine().engine == api::ExecutionEngine::Compiled)
        engine = std::make_shared<api::Engine const>(
            api::EngineConfig { .features = api::compiledFeatures(),
                                .engine = api::ExecutionEngine::Compiled,
                                .cpuFeatures = api::HostCpuFeatureProbe {}.features(),
                                .codeMemory = memory });
    return ObjectFixture { .key = cache::testing::fixedSealingKey(),
                           .validated = std::move(sample.module),
                           .moduleBytes = std::move(sample.bytes),
                           .configs = std::move(configs),
                           .engine = std::move(engine),
                           .codeMemory = std::move(memory) };
}

bool reachedStructureCheck(SplicedLoad const& load) noexcept
{
    switch (load.stage)
    {
        case LoadStage::NoEngine:
        case LoadStage::NotAnObject: return false;
        case LoadStage::Loaded: return true;
        case LoadStage::Refused: break;
    }
    if (std::holds_alternative<api::CompileRefused>(*load.refusal))
        return true; // The artifact cap, which follows the structure check.
    auto const* const refused = std::get_if<api::PrecompiledRefused>(&*load.refusal);
    return refused != nullptr
           && (refused->reason == api::PrecompiledRefusal::StructureInvalid
               || refused->reason == api::PrecompiledRefusal::FaultHandlerMissing);
}

std::expected<SplicedLoad, std::string> loadSpliced(ObjectFixture const& fixture,
                                                    std::span<std::byte const> input)
{
    if (!fixture.engine)
        return SplicedLoad { .stage = LoadStage::NoEngine, .refusal = std::nullopt };
    auto const accepted = cache::acceptFromTrustedChannel(bytesOf(input), objectLimits());
    if (!accepted)
        return SplicedLoad { .stage = LoadStage::NotAnObject, .refusal = std::nullopt };
    auto const& view = accepted->view();
    // The accepted object's source already names its module bytes (the channel checks it), as sealObject()
    // requires, so it needs no fix-up.
    auto const& source = view.source;
    // The caller's bytes for an embedded module; a core module carries its own.
    auto const caller = api::CallerModuleBytes {
        .bytes = std::holds_alternative<cache::CoreModuleSource>(source)
                     ? std::span<std::byte const> {}
                     : std::span<std::byte const> { fixture.moduleBytes },
    };
    // The object is loaded for the list its source names, so that only a payload of another list is refused
    // for it.
    auto const* const core = std::get_if<cache::CoreModuleSource>(&source);
    auto const contextSlots = core != nullptr
                                  ? std::span<runtime::ContextSlotImport const> { core->contextSlots }
                                  : std::span<runtime::ContextSlotImport const> {};
    // Sealing an input that is near the limit can overshoot it (the engine's identity may encode longer than
    // the input's own); sealObject() aborts on that, so it is no object this target can load.
    auto contents = cache::ObjectContents { .source = source,
                                            .identity = fixture.engine->identity(),
                                            .moduleBytes = view.moduleBytes,
                                            .payload = { view.payload.begin(), view.payload.end() } };
    if (!cache::fitsWithin(contents, objectLimits()))
        return SplicedLoad { .stage = LoadStage::NotAnObject, .refusal = std::nullopt };
    auto const sealed = cache::sealObject(fixture.key, std::move(contents), objectLimits());
    auto const channel = cache::acceptFromTrustedChannel(bytesOf(sealed.bytes()), objectLimits());
    if (!channel)
        return std::unexpected { "a sealed object was refused by the trusted channel" };
    // The two views are the one object, read from its construction and from its bytes: compared field by
    // field, so that one load through either overload decides the outcome of both.
    if (auto const field = firstDifference(sealed.view(), channel->view()); !field.empty())
        return std::unexpected { std::format("the sealed and the parsed view of one object differ in {}",
                                             field) };

    // The overload alternates with a bit of the input (its last byte, the MAC's for an envelope), so that
    // both stay covered while each input is loaded once.
    auto const sealsBefore = fixture.codeMemory->seals();
    auto const route = !input.empty() && (std::to_integer<unsigned>(input.back()) & 1U) != 0
                           ? LoadRoute::TrustedChannel
                           : LoadRoute::Verified;
    auto const loaded = route == LoadRoute::TrustedChannel
                            ? fixture.engine->loadPrecompiled(*channel, caller, contextSlots)
                            : fixture.engine->loadPrecompiled(sealed, caller, contextSlots);
    auto const sealsAfter = fixture.codeMemory->seals();
    if (loaded.has_value())
    {
        if (sealsAfter == sealsBefore)
            return std::unexpected { "a loaded object sealed no code" };
        return SplicedLoad { .route = route, .stage = LoadStage::Loaded, .refusal = std::nullopt };
    }
    if (sealsAfter != sealsBefore)
        return std::unexpected { "a refused object sealed code" };
    return SplicedLoad { .route = route, .stage = LoadStage::Refused, .refusal = loaded.error() };
}

std::string_view firstDifference(cache::ObjectView const& a, cache::ObjectView const& b) noexcept
{
    if (a.key != b.key)
        return "key";
    if (a.keyId != b.keyId)
        return "key id";
    if (a.source != b.source)
        return "source";
    if (a.build != b.build)
        return "build identity";
    if (a.identity != b.identity)
        return "identity";
    if (!std::ranges::equal(a.moduleBytes, b.moduleBytes))
        return "module bytes";
    if (!std::ranges::equal(a.payload, b.payload))
        return "payload";
    return {};
}

std::expected<VerifyStage, std::string> verifyStageOf(ObjectFixture const& fixture,
                                                      std::span<std::byte const> input)
{
    auto const verified = cache::verifyObject(fixture.key, bytesOf(input), objectLimits());
    if (!verified)
        return VerifyStage::Refused;
    if (cache::isTorn(verified->bytes()))
        return std::unexpected { "verifyObject accepted an object whose lengths do not sum to its size" };
    if (!cache::fitsWithin(*verified, objectLimits()))
        return std::unexpected { "verifyObject accepted an object beyond its own limits" };
    return VerifyStage::Verified;
}

std::expected<PayloadStage, std::string> payloadStageOf(ObjectFixture const& fixture,
                                                        std::span<std::byte const> input)
{
    auto stage = PayloadStage::Undecodable;
    for (auto const& config: fixture.configs)
    {
        auto const decoded = object::decodePayload(input, config, payloadLimits());
        if (!decoded)
            continue;
        // A payload that decodes must decode again from its own encoding, to the same code: the decoder reads
        // what the encoder writes (skipped for code that holds fewer bytes than it says, which the encoder
        // may not take: the structure check refuses that).
        if (decoded->code.code.size() == decoded->code.codeBytes)
        {
            auto const again = object::decodePayload(
                object::encodePayload(decoded->code, decoded->moduleHash), config, payloadLimits());
            if (!again || !(again->code == decoded->code) || again->moduleHash != decoded->moduleHash)
                return std::unexpected { "a decoded payload does not decode again from its own encoding" };
        }
        auto const checked = object::checkStructure(decoded->code, *fixture.validated, config.target);
        stage = std::max(stage, checked ? PayloadStage::StructureChecked : PayloadStage::StructureRefused);
    }
    return stage;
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

ObjectFixture const& sharedObjectFixture()
{
    static auto const fixture = makeObjectFixture();
    return fixture;
}

std::expected<void, std::string> runObjectOnSharedFixture(std::span<std::byte const> input)
{
    return runObject(sharedObjectFixture(), input);
}

std::size_t mutateObjectInput(ObjectFixture const& fixture,
                              std::uint8_t* data,
                              std::size_t size,
                              std::size_t maxSize,
                              unsigned seed,
                              ByteMutator mutate)
{
    auto const plain = [&] {
        return mutate(data, size, maxSize);
    };
    constexpr auto Mode = static_cast<uint8_t>(ObjectMode::LoadPrecompiled);
    if (size == 0 || data[0] != Mode || seed % PlainMutationPeriod == 0 || !fixture.engine)
        return plain();
    auto const envelope = std::as_bytes(std::span { data, size }).subspan(1);
    auto const accepted = cache::acceptFromTrustedChannel(bytesOf(envelope), objectLimits());
    if (!accepted)
        return plain();
    auto const& view = accepted->view();
    // The payload may grow by what the caller leaves free; the rest of the envelope keeps its size.
    // Most mutations keep a section's size: its counts and offsets then still agree with its rows, which a
    // size change breaks at the section's decoder.
    auto const grows = (seed / PlainMutationPeriod) % GrowthPeriod == 0;
    auto const room = maxSize - size;
    // One non-plain mutation in ModuleMutationPeriod mutates the module instead, fixing its hashes up.
    auto mutant =
        (seed / PlainMutationPeriod) % ModuleMutationPeriod == ModuleMutationPeriod - 1
            ? mutatedModule(view,
                            (seed / PlainMutationPeriod / ModuleMutationPeriod) % GrowthPeriod == 0 ? room
                                                                                                    : 0,
                            mutate)
            : std::nullopt;
    if (!mutant)
        mutant = MutatedModule { .source = view.source,
                                 .moduleBytes = { view.moduleBytes.begin(), view.moduleBytes.end() },
                                 .payload = mutatedPayload(view.payload, grows ? room : 0, seed, mutate) };
    // The sealed object must fit sealObject()'s limits, and with the mode byte what the caller leaves: past
    // them the input is left to a plain mutation, never sealed into an abort.
    auto contents = cache::ObjectContents { .source = mutant->source,
                                            .identity = fixture.engine->identity(),
                                            .moduleBytes = mutant->moduleBytes,
                                            .payload = std::move(mutant->payload) };
    if (!cache::fitsWithin(contents, objectLimits()))
        return plain();
    auto const sealed = cache::sealObject(fixture.key, std::move(contents), objectLimits());
    if (sealed.bytes().size() + 1 > maxSize)
        return plain();
    std::ranges::copy(sealed.bytes(), reinterpret_cast<std::byte*>(data + 1));
    return sealed.bytes().size() + 1;
}

std::vector<ObjectSeed> objectSeeds(ObjectFixture const& fixture)
{
    auto seeds = std::vector<ObjectSeed> {};
    for (auto const& config: fixture.configs)
    {
        auto const identity = api::identityOf(api::IdentityInputs {
            .engine = api::ExecutionEngine::Compiled,
            .mode = config.mode,
            .target = config.target,
        });
        auto const architecture = architectureLabel(config.target.architecture);
        for (auto const [index, row]: core::views::enumerate(Modules))
        {
            auto const sample = sampleOf(row.wat);
            auto const moduleHash = cache::hashModule(sample.bytes);
            auto payload =
                object::encodePayload(compiledCode(*sample.module, row.contextSlots, config), moduleHash);
            seeds.push_back(seedOf(
                std::format("payload-{}-{}", architecture, index), ObjectMode::DecodePayload, payload));
            auto const sealed =
                cache::sealObject(fixture.key,
                                  cache::ObjectContents { .source = sourceOf(moduleHash, row.contextSlots),
                                                          .identity = identity,
                                                          .moduleBytes = sample.bytes,
                                                          .payload = std::move(payload) });
            seeds.push_back(seedOf(
                std::format("object-{}-{}", architecture, index), ObjectMode::VerifyObject, sealed.bytes()));
        }
    }
    if (!fixture.engine)
        return seeds;
    for (auto const [index, row]: core::views::enumerate(Modules))
    {
        auto const sample = sampleOf(row.wat);
        auto precompiled = fixture.engine->precompileWithProof(sample.bytes, row.contextSlots);
        Require(precompiled.has_value());
        auto& payload = precompiled->payload;
        auto const sealed = cache::sealObject(
            fixture.key,
            cache::ObjectContents { .source = sourceOf(cache::hashModule(sample.bytes), row.contextSlots),
                                    .identity = fixture.engine->identity(),
                                    .moduleBytes = sample.bytes,
                                    .payload = payload });
        seeds.push_back(seedOf(std::format("load-{}", index), ObjectMode::LoadPrecompiled, sealed.bytes()));
        if (index != 0)
            continue;
        // An embedded core module carries no bytes of its own; the caller supplies them
        // (fixture.moduleBytes).
        auto const embedded = cache::sealObject(
            fixture.key,
            cache::ObjectContents { .source =
                                        cache::EmbeddedCoreModuleSource { .componentHash = {}, .ordinal = 0 },
                                    .identity = fixture.engine->identity(),
                                    .moduleBytes = {},
                                    .payload = std::move(payload) });
        seeds.push_back(seedOf("load-embedded", ObjectMode::LoadPrecompiled, embedded.bytes()));
    }
    return seeds;
}

} // namespace isoline::fuzz::objects
