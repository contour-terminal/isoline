// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

using isoline::FeatureSet;
using isoline::api::EngineIdentity;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::IdentityInputs;
using isoline::api::identityOf;
using isoline::cache::decodeIdentity;
using isoline::cache::encodeIdentity;
using isoline::cache::ObjectError;
using isoline::compiler::CompileLimits;
using isoline::compiler::SpectreGuard;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::interpreter::Dispatch;
using isoline::runtime::MemoryLayout;

namespace
{

/// A row of the round-trip table: an identity, as identityOf() builds it.
struct IdentityRow
{
    std::string_view name;    ///< For the report.
    IdentityInputs inputs {}; ///< What identityOf() builds it from.
};

/// Wasmtime's layout, as the guard rows name it.
constexpr auto ParityLayout =
    MemoryLayout { .reservationBytes = uint64_t { 4 } << 30, .guardBytes = uint64_t { 32 } << 20 };

/// Every engine, both modes, both bounds modes, every ABI (Apple's among them), both architectures.
constexpr auto IdentityRows = std::to_array<IdentityRow>({
    { "reference", { .engine = ExecutionEngine::Reference } },
    { "reference deterministic wasm3",
      { .engine = ExecutionEngine::Reference,
        .mode = ExecutionMode::Deterministic,
        .features = FeatureSet::wasm3() } },
    { "interpreter switch", { .engine = ExecutionEngine::Interpreter, .dispatch = Dispatch::Switch } },
    { "interpreter threaded deterministic",
      { .engine = ExecutionEngine::Interpreter,
        .mode = ExecutionMode::Deterministic,
        .features = FeatureSet::all(),
        .dispatch = Dispatch::Threaded } },
    { "interpreter of debug code",
      { .engine = ExecutionEngine::Interpreter,
        .dispatch = Dispatch::Switch,
        .debugCode = isoline::runtime::DebugCode::Emitted } },
    { "compiled x64 systemv explicit",
      { .engine = ExecutionEngine::Compiled,
        .features = FeatureSet::wasm2(),
        .spectre = SpectreGuard::Disabled,
        .compileLimits = CompileLimits { .maxFunctionBodyUnits = 1, .maxPoolEntries = 300 },
        .target = { .architecture = Architecture::X64,
                    .abi = OperatingSystemAbi::SystemV,
                    .features = isoline::compiler::machine::featuresOf(Architecture::X64) } } },
    { "compiled x64 windows guard",
      { .engine = ExecutionEngine::Compiled,
        .features = FeatureSet::wasm3(),
        .target = { .architecture = Architecture::X64,
                    .abi = OperatingSystemAbi::Windows,
                    .features = CpuFeatures {}.with(CpuFeature::Sse41) },
        .guardLayout = ParityLayout } },
    { "compiled arm64 apple guard deterministic",
      { .engine = ExecutionEngine::Compiled,
        .mode = ExecutionMode::Deterministic,
        .features = FeatureSet::all(),
        .compileLimits =
            CompileLimits { .maxLiveInEntries = std::numeric_limits<uint64_t>::max(),
                            .artifactBytesPerMemoryAccess = std::numeric_limits<uint32_t>::max() },
        .target = { .architecture = Architecture::Arm64,
                    .abi = OperatingSystemAbi::Apple,
                    .features = CpuFeatures {}.with(CpuFeature::Cssc) },
        .guardLayout = MemoryLayout { .reservationBytes = (uint64_t { 1 } << 20) + (uint64_t { 16 } << 10),
                                      .guardBytes = isoline::runtime::MaximumGuardBytes } } },
    { "compiled arm64 systemv explicit baseline",
      { .engine = ExecutionEngine::Compiled,
        .target = { .architecture = Architecture::Arm64, .abi = OperatingSystemAbi::SystemV } } },
    { "compiled x64 systemv explicit with observer polls",
      { .engine = ExecutionEngine::Compiled,
        .target = { .architecture = Architecture::X64, .abi = OperatingSystemAbi::SystemV },
        .observerPolls = isoline::compiler::ObserverPolls::Emitted } },
    { "compiled arm64 apple explicit with a speculation barrier",
      { .engine = ExecutionEngine::Compiled,
        .target = { .architecture = Architecture::Arm64, .abi = OperatingSystemAbi::Apple },
        .speculationBarrier = isoline::compiler::SpeculationBarrier::AfterClamp } },
});

/// Appends @p value to @p out as an unsigned LEB128: the test's own spelling of the format.
void appendVarint(std::vector<std::byte>& out, uint64_t value)
{
    while (value >= 0x80)
    {
        out.push_back(static_cast<std::byte>((value & 0x7FU) | 0x80U));
        value >>= 7U;
    }
    out.push_back(static_cast<std::byte>(value));
}

/// One field of a hand-written encoding: its id, then its values, each a varint.
struct Field
{
    uint8_t id = 0;               ///< The field id.
    std::vector<uint64_t> values; ///< Its value, or a presence byte and the values after it.
};

/// The fields of EngineIdentity {}, written out: the reference engine's canonical identity.
[[nodiscard]] std::vector<Field> defaultFields()
{
    auto const limits = CompileLimits {};
    return {
        { 0, { 0 } },                                    // engine: Reference
        { 1, { 0 } },                                    // mode: Production
        { 2, { 0 } },                                    // features: none
        { 3, { 1 } },                                    // spectre: Enabled
        { 4, { limits.maxFunctionBodyUnits } },          //
        { 5, { limits.maxFunctionInstructions } },       //
        { 6, { limits.maxBlockParameters } },            //
        { 7, { limits.maxTotalBlockParameters } },       //
        { 8, { limits.maxBranchArguments } },            //
        { 9, { limits.maxPoolEntries } },                //
        { 10, { limits.maxLiveInEntries } },             //
        { 11, { limits.artifactBytesFloor } },           //
        { 12, { limits.artifactBytesCeiling } },         //
        { 13, { limits.artifactBytesPerMemoryAccess } }, //
        { 14, { 0 } },                                   // architecture: X64
        { 15, { 0 } },                                   // abi: SystemV
        { 16, { 0 } },                                   // CPU features: none
        { 17, { 0 } },                                   // guard layout: absent
        { 18, { 0 } },                                   // dispatch: absent
        { 19, { 0 } },                                   // observer polls: Omitted
        { 20, { limits.maxExceptionEdges } },            //
        { 21, { limits.maxRootCells } },                 //
        { 22, { limits.maxStackMapSlots } },             //
        { 23, { 0 } },                                   // speculation barrier: None
        { 24, { 1 } },                                   // row context entry: SameInstanceKept
        { 25, { 0 } },                                   // root policy: AbstractStack
        { 26, { 0 } },                                   // collector moves: No
        { 27, { 0 } },                                   // collector barrier: None
        { 28, { 0 } },                                   // object layout version: none
        { 29, { 0 } },                                   // debug code: Omitted
    };
}

/// The bytes of @p fields.
[[nodiscard]] std::vector<std::byte> bytesOf(std::span<Field const> fields)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const& field: fields)
    {
        bytes.push_back(static_cast<std::byte>(field.id));
        for (auto const value: field.values)
            appendVarint(bytes, value);
    }
    return bytes;
}

/// Hand-written defaults with field @p id's values replaced by @p values.
[[nodiscard]] std::vector<std::byte> withField(uint8_t id, std::vector<uint64_t> values)
{
    auto fields = defaultFields();
    fields.at(id).values = std::move(values);
    return bytesOf(fields);
}

/// Hand-written defaults with field @p id's encoding replaced by its id and the raw @p encoded bytes.
[[nodiscard]] std::vector<std::byte> withRawField(uint8_t id, std::span<std::byte const> encoded)
{
    auto const fields = defaultFields();
    auto bytes = bytesOf(std::span { fields }.first(id));
    bytes.push_back(static_cast<std::byte>(id));
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    auto const rest = bytesOf(std::span { fields }.subspan(id + 1));
    bytes.insert(bytes.end(), rest.begin(), rest.end());
    return bytes;
}

/// @p value's LEB128 padded to @p groups bytes by zero groups, the last of which holds @p last.
/// @param value Below 2^63.
/// @param groups How many bytes to write.
/// @param last The last byte, its continuation bit clear for a complete varint.
[[nodiscard]] std::vector<std::byte> paddedVarint(uint64_t value, size_t groups, uint8_t last)
{
    auto bytes = std::vector<std::byte> {};
    appendVarint(bytes, value);
    bytes.resize(groups - 1, std::byte { 0 });
    for (auto& byte: bytes)
        byte |= std::byte { 0x80 };
    bytes.push_back(static_cast<std::byte>(last));
    return bytes;
}

/// A refusal row: a name and the bytes refused.
struct RefusalRow
{
    std::string_view name;        ///< For the report.
    std::vector<std::byte> bytes; ///< What decodeIdentity() must refuse.
};

/// @return @p bytes' decoding's error; nullopt where it decoded.
[[nodiscard]] std::optional<ObjectError> refusalOf(std::span<std::byte const> bytes)
{
    auto const decoded = decodeIdentity(bytes);
    if (decoded)
        return std::nullopt;
    return decoded.error();
}

} // namespace

TEST_CASE("IdentityEncoding.roundTrips")
{
    auto const& row = GENERATE(from_range(IdentityRows));
    CAPTURE(row.name);
    auto const identity = identityOf(row.inputs);
    auto const bytes = encodeIdentity(identity);
    auto const decoded = decodeIdentity(bytes);
    REQUIRE(decoded.has_value());
    CHECK(*decoded == identity);
    CHECK(encodeIdentity(*decoded) == bytes);
}

TEST_CASE("IdentityEncoding.everyShapeSealsAndVerifies")
{
    // What seals must verify: a shape sealObject() takes and decodeIdentity() refuses would be stored, then
    // refused, removed and compiled again on every run.
    auto const& row = GENERATE(from_range(IdentityRows));
    CAPTURE(row.name);
    auto const identity = identityOf(row.inputs);
    REQUIRE(isoline::cache::isCanonicalIdentity(identity));
    auto secret = std::array<std::byte, isoline::cache::MacKey::Bytes> {};
    secret.fill(std::byte { 0x5A });
    auto key = isoline::cache::MacKey::fromBytes(secret);
    REQUIRE(key.has_value());
    auto const moduleBytes =
        std::array<std::byte, 8> { std::byte { 0x00 }, std::byte { 0x61 }, std::byte { 0x73 },
                                   std::byte { 0x6D }, std::byte { 0x01 }, std::byte { 0x00 },
                                   std::byte { 0x00 }, std::byte { 0x00 } };
    auto const contents = isoline::cache::ObjectContents {
        .source = isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(moduleBytes) },
        .identity = identity,
        .moduleBytes = moduleBytes,
        .payload = std::vector<std::byte>(5, std::byte { 0x11 }),
    };
    CHECK(isoline::cache::fitsWithin(contents, isoline::cache::ObjectLimits {}));
    auto const sealed = isoline::cache::sealObject(*key, contents);
    auto const bytes = std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() };
    auto const verified = isoline::cache::verifyObject(*key, bytes, isoline::cache::ObjectLimits {});
    REQUIRE(verified.has_value());
    CHECK(verified->view().identity == identity);
}

TEST_CASE("IdentityEncoding.nonCanonicalIdentitiesDoNotFit")
{
    auto identity = EngineIdentity {};
    identity.guardLayout = MemoryLayout {};
    REQUIRE_FALSE(isoline::cache::isCanonicalIdentity(identity));
    auto const contents = isoline::cache::ObjectContents {
        .source = isoline::cache::CoreModuleSource {}, .identity = identity, .moduleBytes = {}, .payload = {}
    };
    CHECK_FALSE(isoline::cache::fitsWithin(contents, isoline::cache::ObjectLimits {}));
}

namespace
{

/// The features field of a compiled engine's wasm3 identity, from the compiler's rows: each feature of wasm3
/// whose row is Compiled sets its bit (identityOf() drops the ones the compiler defers).
/// @return The field's value.
[[nodiscard]] uint64_t compiledWasm3Bits() noexcept
{
    auto bits = uint64_t {};
    for (auto const& row: isoline::compiler::CompilerFeatureTable)
        if (FeatureSet::wasm3().has(row.feature)
            && row.support == isoline::compiler::CompilerSupport::Compiled)
            bits |= uint64_t { 1 } << static_cast<unsigned>(row.feature);
    return bits;
}

} // namespace

TEST_CASE("IdentityEncoding.isTheWrittenFormat")
{
    // The format pinned byte for byte by the test's own encoder: every field id, in order, then its LEB128.
    auto const expected = bytesOf(defaultFields());
    CHECK(encodeIdentity(EngineIdentity {}) == expected);
    auto const guarded = identityOf(IdentityRows[6].inputs);
    auto fields = defaultFields();
    fields[0].values = { 2 };                                                          // Compiled
    fields[2].values = { compiledWasm3Bits() };                                        // wasm3, compiled part
    fields[15].values = { 1 };                                                         // Windows
    fields[16].values = { 1 };                                                         // Sse41
    fields[17].values = { 1, ParityLayout.reservationBytes, ParityLayout.guardBytes }; // present
    fields[25].values = { 1 };                                                         // Live: Production's
    fields[26].values = { 1 };                                                         // moving collectors
    fields[28].values = { isoline::garbagecollection::ObjectLayoutVersion };           // the layout's version
    CHECK(encodeIdentity(guarded) == bytesOf(fields));
}

TEST_CASE("IdentityEncoding.refusesUnknownEnumerators")
{
    auto const rows = std::to_array<RefusalRow>({
        { "execution mode 7", withField(1, { 7 }) },
        { "execution engine past the last", withField(0, { 3 }) },
        { "spectre guard past the last", withField(3, { 2 }) },
        { "architecture past the last", withField(14, { 2 }) },
        { "abi past the last", withField(15, { 3 }) },
        { "dispatch past the last", withField(18, { 1, 3 }) },
        { "observer polls past the last", withField(19, { 2 }) },
        { "speculation barrier past the last", withField(23, { 2 }) },
        { "row context entry past the last", withField(24, { 2 }) },
        { "debug code past the last", withField(29, { 2 }) },
        { "unknown feature bit", withField(2, { uint64_t { 1 } << isoline::FeatureCount }) },
        { "unknown CPU feature bit",
          withField(16, { uint64_t { 1 } << isoline::compiler::machine::CpuFeatureCount }) },
        { "trailing byte",
          [] {
              auto bytes = bytesOf(defaultFields());
              bytes.push_back(std::byte { 0 });
              return bytes;
          }() },
    });
    REQUIRE(decodeIdentity(bytesOf(defaultFields())).has_value());
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(refusalOf(row.bytes) == ObjectError::BadIdentity);
    }
}

TEST_CASE("IdentityEncoding.refusesMalformedBytes")
{
    auto const valid = bytesOf(defaultFields());
    auto const rows = std::to_array<RefusalRow>({
        { "empty", {} },
        { "last field missing", { valid.begin(), std::prev(valid.end(), 2) } },
        { "cut inside a varint", { valid.begin(), std::next(valid.begin(), 9) } },
        { "presence byte 2", withField(17, { 2 }) },
        { "dispatch presence byte 2", withField(18, { 2 }) },
        { "presence byte 2 on an otherwise valid interpreter identity",
          [] {
              // {..., dispatch id, Present, enumerator, observer polls id, enumerator, then the exception
              // edges', root cells' and stack-map slots' ids and varints (4'000'000 in four bytes, 100'000 in
              // three, 16'000'000 in four), the speculation barrier's, the row context entry's and the debug
              // code's ids and enumerators}: the presence byte alone is wrong.
              auto bytes = encodeIdentity(identityOf(IdentityRows[2].inputs));
              auto const presence = std::prev(bytes.end(), 24);
              REQUIRE(*presence == std::byte { 1 });
              *presence = std::byte { 2 };
              return bytes;
          }() },
        { "presence byte 255", withField(17, { 255 }) },
        { "u32 limit past its type", withField(6, { uint64_t { 1 } << 32U }) },
        { "unknown field id",
          [] {
              auto fields = defaultFields();
              fields.push_back({ 25, { 0 } });
              return bytesOf(fields);
          }() },
        { "fields out of order",
          [] {
              auto fields = defaultFields();
              std::swap(fields[0], fields[1]);
              return bytesOf(fields);
          }() },
        { "field repeated",
          [] {
              auto fields = defaultFields();
              fields.insert(std::next(fields.begin()), fields[0]);
              return bytesOf(fields);
          }() },
        { "overlong varint",
          [] {
              auto bytes = std::vector<std::byte> { std::byte { 0 }, std::byte { 0x80 }, std::byte { 0x00 } };
              auto const fields = defaultFields();
              auto const rest = bytesOf(std::span { fields }.subspan(1));
              bytes.insert(bytes.end(), rest.begin(), rest.end());
              return bytes;
          }() },
        { "varint past 64 bits",
          [] {
              auto encoded = std::vector<std::byte>(9, std::byte { 0xFF });
              encoded.push_back(std::byte { 0x02 });
              return withRawField(4, encoded);
          }() },
        { "tenth group above bit 63, the value in range without it",
          withRawField(4, paddedVarint(defaultFields()[4].values[0], 10, 0x02)) },
        { "ten groups, every one continued",
          withRawField(4, paddedVarint(defaultFields()[4].values[0], 10, 0x80)) },
        { "varint of eleven groups", withRawField(4, std::vector<std::byte>(11, std::byte { 0x80 })) },
        { "overlong guard reservation, a guard after it",
          [] {
              auto const fields = defaultFields();
              auto bytes = bytesOf(std::span { fields }.first(17));
              bytes.push_back(static_cast<std::byte>(17));
              bytes.push_back(std::byte { 1 });
              bytes.push_back(std::byte { 0x80 });
              bytes.push_back(std::byte { 0x00 });
              bytes.push_back(std::byte { 0x05 });
              auto const rest = bytesOf(std::span { fields }.subspan(18));
              bytes.insert(bytes.end(), rest.begin(), rest.end());
              return bytes;
          }() },
        { "guard layout cut after its presence byte",
          [] {
              auto const fields = defaultFields();
              auto bytes = bytesOf(std::span { fields }.first(17));
              bytes.push_back(static_cast<std::byte>(17));
              bytes.push_back(std::byte { 1 });
              bytes.push_back(std::byte { 0x80 });
              return bytes;
          }() },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(refusalOf(row.bytes) == ObjectError::BadIdentity);
    }
}

TEST_CASE("IdentityEncoding.refusesNonCanonical")
{
    // Identities identityOf() never builds: each encodes, and none decodes.
    auto const reference = EngineIdentity {};
    auto const compiled = identityOf(IdentityRows[6].inputs);
    auto const interpreter = identityOf(IdentityRows[2].inputs);
    auto const unclosed = [] {
        for (auto const& row: isoline::FeatureTable)
            if (row.prerequisites != FeatureSet::none())
                return FeatureSet::none().with(row.feature);
        return FeatureSet::none();
    }();
    REQUIRE_FALSE(unclosed.checkPrerequisites().has_value());
    struct NonCanonicalRow
    {
        std::string_view name;
        EngineIdentity identity;
    };
    auto const with = [](EngineIdentity identity, auto mutate) {
        mutate(identity);
        return identity;
    };
    auto const rows = std::to_array<NonCanonicalRow>({
        { "reference with a guard layout", with(reference, [](auto& i) { i.guardLayout = ParityLayout; }) },
        { "reference with a non-canonical target",
          with(reference, [](auto& i) { i.target.architecture = Architecture::Arm64; }) },
        { "reference with CPU features",
          with(reference, [](auto& i) { i.target.features = CpuFeatures {}.with(CpuFeature::Avx); }) },
        { "reference with the guard disabled",
          with(reference, [](auto& i) { i.spectre = SpectreGuard::Disabled; }) },
        { "reference with other caps", with(reference, [](auto& i) { i.compileLimits.maxPoolEntries = 1; }) },
        { "reference with a dispatch", with(reference, [](auto& i) { i.dispatch = Dispatch::Switch; }) },
        { "interpreter without a dispatch", with(interpreter, [](auto& i) { i.dispatch = std::nullopt; }) },
        { "interpreter with a guard layout",
          with(interpreter, [](auto& i) { i.guardLayout = ParityLayout; }) },
        { "interpreter with observer polls emitted",
          with(interpreter, [](auto& i) { i.observerPolls = isoline::compiler::ObserverPolls::Emitted; }) },
        { "interpreter with a speculation barrier",
          with(interpreter,
               [](auto& i) { i.speculationBarrier = isoline::compiler::SpeculationBarrier::AfterClamp; }) },
        { "reference with debug code",
          with(reference, [](auto& i) { i.debugCode = isoline::runtime::DebugCode::Emitted; }) },
        { "compiled with debug code",
          with(compiled, [](auto& i) { i.debugCode = isoline::runtime::DebugCode::Emitted; }) },
        { "compiled with a dispatch", with(compiled, [](auto& i) { i.dispatch = Dispatch::Threaded; }) },
        { "an x64 target with arm64's CPU features",
          with(compiled,
               [](auto& i) {
                   i.target.architecture = Architecture::X64;
                   i.target.features = CpuFeatures {}.with(CpuFeature::Cssc);
               }) },
        { "features without their prerequisites", with(reference, [&](auto& i) { i.features = unclosed; }) },
        { "a guard past the largest",
          with(compiled,
               [](auto& i) { i.guardLayout->guardBytes = isoline::runtime::MaximumGuardBytes + 1; }) },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(refusalOf(encodeIdentity(row.identity)) == ObjectError::BadIdentity);
    }
}
