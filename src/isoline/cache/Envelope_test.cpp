// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <iostream>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/cache/detail/EnvelopeSeams.hpp>
#include <isoline/cache/detail/ParseObject.hpp>
#include <isoline/cache/testing/SealWithBuild.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

using isoline::api::EngineIdentity;
using isoline::cache::BuildIdentity;
using isoline::cache::buildIdentity;
using isoline::cache::CoreModuleSource;
using isoline::cache::deriveKey;
using isoline::cache::Digest;
using isoline::cache::EmbeddedCoreModuleSource;
using isoline::cache::EnvelopeField;
using isoline::cache::EnvelopeFields;
using isoline::cache::EnvelopeFieldUse;
using isoline::cache::EnvelopeHeaderBytes;
using isoline::cache::EnvelopeMacBytes;
using isoline::cache::EnvelopeOverheadBytes;
using isoline::cache::hashModule;
using isoline::cache::MacKey;
using isoline::cache::ObjectContents;
using isoline::cache::ObjectError;
using isoline::cache::ObjectLimits;
using isoline::cache::ObjectView;
using isoline::cache::rowOf;
using isoline::cache::TrustedChannelObject;
using isoline::cache::VerifiedObject;

namespace
{

/// A module of three functions, each `() -> ()` with an empty body: type, function and code sections.
constexpr auto ThreeFunctionModule = std::to_array<std::uint8_t>({
    0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,                         // magic, version
    0x01, 0x04, 0x01, 0x60, 0x00, 0x00,                                     // type: () -> ()
    0x03, 0x04, 0x03, 0x00, 0x00, 0x00,                                     // three functions of type 0
    0x0A, 0x0A, 0x03, 0x02, 0x00, 0x0B, 0x02, 0x00, 0x0B, 0x02, 0x00, 0x0B, // three empty bodies
});

/// @return The module's bytes.
[[nodiscard]] std::span<std::byte const> moduleBytes() noexcept
{
    return std::as_bytes(std::span { ThreeFunctionModule });
}

/// @return A key whose secret is @p fill in every byte.
[[nodiscard]] MacKey keyOf(std::uint8_t fill)
{
    auto secret = std::array<std::byte, MacKey::Bytes> {};
    secret.fill(std::byte { fill });
    auto key = MacKey::fromBytes(secret);
    REQUIRE(key.has_value());
    return std::move(*key);
}

/// @return The identity of a compiled engine for arm64's baseline.
[[nodiscard]] EngineIdentity compiledIdentity()
{
    return isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = isoline::api::ExecutionEngine::Compiled,
        .target = { .architecture = isoline::compiler::machine::Architecture::Arm64,
                    .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV },
    });
}

/// @return @p count bytes counting up from @p first.
[[nodiscard]] std::vector<std::byte> countingBytes(std::size_t count, std::uint8_t first)
{
    auto bytes = std::vector<std::byte>(count);
    for (auto const [index, byte]: std::views::zip(std::views::iota(std::size_t { first }), bytes))
        byte = static_cast<std::byte>(index);
    return bytes;
}

/// @return The contents of an object of the three-function module.
[[nodiscard]] ObjectContents coreContents()
{
    return ObjectContents {
        .source = CoreModuleSource { .moduleHash = hashModule(moduleBytes()) },
        .identity = compiledIdentity(),
        .moduleBytes = moduleBytes(),
        .payload = countingBytes(24, 0x40),
    };
}

/// @return coreContents() compiled for two context slot imports.
[[nodiscard]] ObjectContents listedContents()
{
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    auto contents = coreContents();
    std::get<CoreModuleSource>(contents.source).contextSlots = {
        { .function = 3, .access = { .direction = Get, .width = Bits32, .slot = 0 } },
        { .function = 5, .access = { .direction = Set, .width = Bits64, .slot = 1 } },
    };
    return contents;
}

/// @return The contents of an object of a component's embedded core module.
[[nodiscard]] ObjectContents embeddedContents()
{
    auto componentHash = Digest {};
    componentHash.fill(std::byte { 0xC0 });
    return ObjectContents {
        .source = EmbeddedCoreModuleSource { .componentHash = componentHash, .ordinal = 7 },
        .identity = compiledIdentity(),
        .moduleBytes = {},
        .payload = countingBytes(9, 0x10),
    };
}

/// @return A copy of the bytes of @p object.
[[nodiscard]] std::vector<std::byte> copyOf(VerifiedObject const& object)
{
    return { object.bytes().begin(), object.bytes().end() };
}

/// @return The little-endian number in @p bytes' field @p field.
[[nodiscard]] std::uint64_t readField(std::span<std::byte const> bytes, EnvelopeField field)
{
    auto const& row = rowOf(field);
    auto value = std::uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, row.bytes))
        value |= std::uint64_t { std::to_integer<std::uint8_t>(bytes[row.offset + index]) } << (8 * index);
    return value;
}

/// Writes @p value, little-endian, into @p bytes' field @p field.
void writeField(std::vector<std::byte>& bytes, EnvelopeField field, std::uint64_t value)
{
    auto const& row = rowOf(field);
    REQUIRE(bytes.size() >= row.offset + row.bytes);
    auto const target = std::span { bytes }.subspan(row.offset, row.bytes);
    for (auto const index: std::views::iota(std::size_t { 0 }, target.size()))
        target[index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFU);
}

/// Recomputes the MAC that ends @p bytes under @p key: an object the key holder made, however malformed.
void remac(std::vector<std::byte>& bytes, MacKey const& key)
{
    REQUIRE(bytes.size() >= EnvelopeMacBytes);
    auto const body = std::span<std::byte const> { bytes }.first(bytes.size() - EnvelopeMacBytes);
    auto const mac = key.authenticate(body);
    std::ranges::copy(mac, bytes.end() - static_cast<std::ptrdiff_t>(EnvelopeMacBytes));
}

/// @return The error of @p result, which must be one.
template <typename T>
[[nodiscard]] ObjectError errorOf(std::expected<T, ObjectError> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// Checks that @p view holds @p contents' fields.
void checkViewHolds(ObjectView const& view, ObjectContents const& contents)
{
    CHECK(view.source == contents.source);
    CHECK(view.identity == contents.identity);
    CHECK(std::ranges::equal(view.moduleBytes, contents.moduleBytes));
    CHECK(std::ranges::equal(view.payload, contents.payload));
}

/// Whether bytes() / view() can be called on a temporary @p Object, and on an lvalue.
template <typename Object>
concept BytesOfATemporary = requires(Object object) { std::move(object).bytes(); };
template <typename Object>
concept ViewOfATemporary = requires(Object object) { std::move(object).view(); };
template <typename Object>
concept BytesOfAnObject = requires(Object const& object) { object.bytes(); };
template <typename Object>
concept ViewOfAnObject = requires(Object const& object) { object.view(); };

} // namespace

TEST_CASE("Envelope.objectsAreMoveOnly")
{
    static_assert(!std::is_copy_constructible_v<VerifiedObject>);
    static_assert(!std::is_copy_assignable_v<VerifiedObject>);
    static_assert(std::is_nothrow_move_constructible_v<VerifiedObject>);
    static_assert(std::is_nothrow_move_assignable_v<VerifiedObject>);
    static_assert(!std::is_copy_constructible_v<TrustedChannelObject>);
    static_assert(!std::is_copy_assignable_v<TrustedChannelObject>);
    static_assert(std::is_nothrow_move_constructible_v<TrustedChannelObject>);
    static_assert(!std::is_copy_constructible_v<MacKey>);
    static_assert(!std::is_copy_assignable_v<MacKey>);
    // The accessors refuse a temporary, whose bytes would be gone before the span or view is used.
    static_assert(!BytesOfATemporary<VerifiedObject>);
    static_assert(!ViewOfATemporary<VerifiedObject>);
    static_assert(!ViewOfATemporary<TrustedChannelObject>);
    static_assert(BytesOfAnObject<VerifiedObject>);
    static_assert(ViewOfAnObject<VerifiedObject>);
    static_assert(ViewOfAnObject<TrustedChannelObject>);

    auto const key = keyOf(1);
    auto sealed = isoline::cache::sealObject(key, coreContents());
    auto const* const buffer = sealed.bytes().data();
    auto const moved = std::move(sealed);
    auto const bytes = moved.bytes();
    CHECK(bytes.data() == buffer);
    auto const payload = moved.view().payload;
    CHECK(payload.data() >= bytes.data());
    CHECK(payload.data() + payload.size() <= bytes.data() + bytes.size());
    auto const module = moved.view().moduleBytes;
    CHECK(module.data() >= bytes.data());
    CHECK(module.data() + module.size() <= bytes.data() + bytes.size());
}

TEST_CASE("Envelope.sealThenVerifyRoundTrips")
{
    auto const key = keyOf(2);
    for (auto const& contents: { coreContents(), embeddedContents() })
    {
        auto const sealed = isoline::cache::sealObject(key, contents);
        checkViewHolds(sealed.view(), contents);
        auto const verified = isoline::cache::verifyObject(key, copyOf(sealed), ObjectLimits {});
        REQUIRE(verified.has_value());
        auto const& view = verified->view();
        checkViewHolds(view, contents);
        CHECK(view.keyId == key.id());
        CHECK(view.build == buildIdentity());
        CHECK(view.key == deriveKey(key.id(), contents.source, buildIdentity(), contents.identity));
        CHECK(view.key == sealed.view().key);
        CHECK(std::ranges::equal(verified->bytes(), sealed.bytes()));
    }
}

TEST_CASE("Envelope.sealWithBuildNamesThatBuild")
{
    auto const key = keyOf(3);
    auto other = BuildIdentity {};
    other.value.fill(std::byte { 0x5A });
    REQUIRE(other != buildIdentity());
    auto const contents = coreContents();
    auto const sealed = isoline::cache::testing::sealObjectWithBuild(key, contents, other);
    auto const verified = isoline::cache::verifyObject(key, copyOf(sealed), ObjectLimits {});
    REQUIRE(verified.has_value());
    CHECK(verified->view().build == other);
    CHECK(verified->view().key == deriveKey(key.id(), contents.source, other, contents.identity));
}

TEST_CASE("Envelope.layoutIsThePublishedTable")
{
    auto const key = keyOf(4);
    auto const contents = coreContents();
    auto const sealed = isoline::cache::sealObject(key, contents);
    auto const bytes = sealed.bytes();
    auto const identity = isoline::cache::encodeIdentity(contents.identity);

    CHECK(EnvelopeHeaderBytes == 152);
    CHECK(EnvelopeOverheadBytes == 184);
    CHECK(rowOf(EnvelopeField::CacheKey).offset == 24);
    CHECK(rowOf(EnvelopeField::ModuleLength).offset == 136);
    CHECK(rowOf(EnvelopeField::PayloadLength).offset == 144);

    CHECK(std::ranges::equal(bytes.first(8), isoline::cache::ObjectMagic));
    CHECK(readField(bytes, EnvelopeField::Version) == 10);
    CHECK(std::ranges::equal(bytes.subspan(16, 8), key.id()));
    CHECK(std::ranges::equal(bytes.subspan(24, 32), sealed.view().key.value));
    CHECK(readField(bytes, EnvelopeField::SourceKind) == 0);
    CHECK(readField(bytes, EnvelopeField::Ordinal) == 0);
    CHECK(std::ranges::equal(bytes.subspan(64, 32), hashModule(moduleBytes())));
    CHECK(std::ranges::equal(bytes.subspan(96, 32), buildIdentity().value));
    CHECK(readField(bytes, EnvelopeField::IdentityLength) == identity.size());
    CHECK(readField(bytes, EnvelopeField::ContextSlotsLength) == 0);
    CHECK(readField(bytes, EnvelopeField::ModuleLength) == ThreeFunctionModule.size());
    CHECK(readField(bytes, EnvelopeField::PayloadLength) == contents.payload.size());
    CHECK(bytes.size() == 184 + identity.size() + ThreeFunctionModule.size() + contents.payload.size());
    CHECK(std::ranges::equal(bytes.subspan(152, identity.size()), identity));
    CHECK(
        std::ranges::equal(bytes.subspan(152 + identity.size(), ThreeFunctionModule.size()), moduleBytes()));
    CHECK(std::ranges::equal(bytes.last(32), key.authenticate(bytes.first(bytes.size() - 32))));
    for (auto const& row: EnvelopeFields)
    {
        if (row.use == EnvelopeFieldUse::Reserved)
        {
            CAPTURE(row.offset);
            CHECK(std::ranges::all_of(bytes.subspan(row.offset, row.bytes),
                                      [](std::byte byte) { return byte == std::byte { 0 }; }));
        }
    }

    auto const embedded = isoline::cache::sealObject(key, embeddedContents());
    CHECK(readField(embedded.bytes(), EnvelopeField::SourceKind) == 1);
    CHECK(readField(embedded.bytes(), EnvelopeField::Ordinal) == 7);
    CHECK(readField(embedded.bytes(), EnvelopeField::ModuleLength) == 0);
    CHECK(std::ranges::all_of(embedded.bytes().subspan(64, 32),
                              [](std::byte byte) { return byte == std::byte { 0xC0 }; }));
}

TEST_CASE("Envelope.refusesEveryByteFlip")
{
    auto const key = keyOf(5);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    auto failures = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, sealed.bytes().size()))
    {
        for (auto const bit: std::views::iota(0U, 8U))
        {
            auto bytes = copyOf(sealed);
            bytes[index] ^= static_cast<std::byte>(1U << bit);
            if (isoline::cache::verifyObject(key, std::move(bytes), ObjectLimits {}).has_value())
            {
                UNSCOPED_INFO("byte " << index << " bit " << bit);
                ++failures;
            }
        }
    }
    CHECK(failures == 0);
}

TEST_CASE("Envelope.refusesEveryTruncation")
{
    auto const key = keyOf(6);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    auto failures = std::size_t { 0 };
    for (auto const size: std::views::iota(std::size_t { 0 }, sealed.bytes().size()))
    {
        auto const prefix = sealed.bytes().first(size);
        auto bytes = std::vector<std::byte> { prefix.begin(), prefix.end() };
        if (isoline::cache::verifyObject(key, std::move(bytes), ObjectLimits {}).has_value())
        {
            UNSCOPED_INFO("prefix of " << size);
            ++failures;
        }
    }
    CHECK(failures == 0);
    auto appended = copyOf(sealed);
    appended.push_back(std::byte { 0 });
    CHECK(errorOf(isoline::cache::verifyObject(key, appended, ObjectLimits {})) == ObjectError::MacMismatch);
    auto const shortest = std::vector<std::byte>(EnvelopeOverheadBytes - 1);
    CHECK(errorOf(isoline::cache::verifyObject(key, shortest, ObjectLimits {})) == ObjectError::Truncated);
}

TEST_CASE("Envelope.refusesOversizedObjectsAndForeignMagic")
{
    auto const key = keyOf(7);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    auto const size = sealed.bytes().size();
    CHECK(errorOf(
              isoline::cache::verifyObject(key, copyOf(sealed), ObjectLimits { .maxObjectBytes = size - 1 }))
          == ObjectError::TooLarge);
    CHECK(isoline::cache::verifyObject(key, copyOf(sealed), ObjectLimits { .maxObjectBytes = size })
              .has_value());
    CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(copyOf(sealed),
                                                           ObjectLimits { .maxObjectBytes = size - 1 }))
          == ObjectError::TooLarge);

    for (auto const index: std::views::iota(std::size_t { 0 }, isoline::cache::ObjectMagic.size()))
    {
        CAPTURE(index);
        auto bytes = copyOf(sealed);
        bytes[index] ^= std::byte { 0x20 };
        remac(bytes, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, bytes, ObjectLimits {})) == ObjectError::BadMagic);
    }
}

TEST_CASE("Envelope.refusesAnotherUsersKey")
{
    auto const sealed = isoline::cache::sealObject(keyOf(8), coreContents());
    CHECK(errorOf(isoline::cache::verifyObject(keyOf(9), copyOf(sealed), ObjectLimits {}))
          == ObjectError::ForeignKey);
}

TEST_CASE("Envelope.checksTheMacBeforeDecoding")
{
    auto const key = keyOf(10);
    auto const contents = coreContents();
    auto const sealed = isoline::cache::sealObject(key, contents);
    auto const identityBytes = isoline::cache::encodeIdentity(contents.identity).size();
    REQUIRE(identityBytes >= 10);

    // A 10-byte overlong varint: nine continuation bytes and a zero, over the identity's first bytes.
    auto hostile = copyOf(sealed);
    REQUIRE(hostile.size() >= EnvelopeHeaderBytes + 10);
    auto const varint = std::span { hostile }.subspan(EnvelopeHeaderBytes, 10);
    std::ranges::fill(varint.first(9), std::byte { 0x80 });
    varint[9] = std::byte { 0x00 };

    auto decodes = std::size_t { 0 };
    auto const countingDecode = [&decodes](std::span<std::byte const> bytes) {
        ++decodes;
        return isoline::cache::decodeIdentity(bytes);
    };
    auto const unsealed = isoline::cache::detail::verifyObject(
        key, hostile, ObjectLimits {}, isoline::cache::detail::IdentityDecoder { countingDecode });
    CHECK(errorOf(unsealed) == ObjectError::MacMismatch);
    CHECK(decodes == 0);

    // The same bytes MAC'd by the key holder reach the decoder, which refuses them.
    remac(hostile, key);
    auto const resealed = isoline::cache::detail::verifyObject(
        key, std::move(hostile), ObjectLimits {}, isoline::cache::detail::IdentityDecoder { countingDecode });
    CHECK(errorOf(resealed) == ObjectError::BadIdentity);
    CHECK(decodes == 1);
}

TEST_CASE("Envelope.refusesHostileLengths")
{
    auto const key = keyOf(11);
    auto const sealed = isoline::cache::sealObject(key, coreContents());

    struct LengthRow
    {
        std::string_view name;
        EnvelopeField field;
        std::uint64_t value;
        ObjectLimits limits;
    };
    auto const permissive = ObjectLimits { .maxObjectBytes = std::numeric_limits<std::uint64_t>::max(),
                                           .maxIdentityBytes = std::numeric_limits<std::uint32_t>::max(),
                                           .maxModuleBytes = std::numeric_limits<std::uint64_t>::max() };
    auto const rows = std::to_array<LengthRow>({
        { "identity of 2^32 - 1", EnvelopeField::IdentityLength, 0xFFFF'FFFF, ObjectLimits {} },
        { "identity over its cap", EnvelopeField::IdentityLength, 4'097, ObjectLimits {} },
        { "module over its cap",
          EnvelopeField::ModuleLength,
          (std::uint64_t { 64 } << 20) + 1,
          ObjectLimits {} },
        { "payload of 2^63", EnvelopeField::PayloadLength, std::uint64_t { 1 } << 63, ObjectLimits {} },
        { "module overflowing the sum", EnvelopeField::ModuleLength, ~std::uint64_t { 0 } - 100, permissive },
        { "payload overflowing the sum",
          EnvelopeField::PayloadLength,
          ~std::uint64_t { 0 } - 100,
          permissive },
        { "payload one short", EnvelopeField::PayloadLength, 23, ObjectLimits {} },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto bytes = copyOf(sealed);
        writeField(bytes, row.field, row.value);
        remac(bytes, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, bytes, row.limits)) == ObjectError::LengthMismatch);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, row.limits))
              == ObjectError::LengthMismatch);
    }

    // A length that states more than there is: the object was cut short.
    auto longer = copyOf(sealed);
    writeField(longer, EnvelopeField::PayloadLength, 25);
    remac(longer, key);
    CHECK(errorOf(isoline::cache::verifyObject(key, longer, ObjectLimits {})) == ObjectError::Truncated);
}

TEST_CASE("Envelope.refusesLengthsWhoseSumWrapsToTheSize")
{
    // A module length of 2^64 - 1000 and a payload length that adds the 1000 back, and the object's real
    // parts: the sum wraps around to exactly the size. Only the overflow check tells it from a sound object.
    auto const key = keyOf(15);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    auto const parts = sealed.view().moduleBytes.size() + sealed.view().payload.size();
    auto const permissive = ObjectLimits { .maxObjectBytes = std::numeric_limits<std::uint64_t>::max(),
                                           .maxIdentityBytes = std::numeric_limits<std::uint32_t>::max(),
                                           .maxModuleBytes = std::numeric_limits<std::uint64_t>::max() };
    auto bytes = copyOf(sealed);
    writeField(bytes, EnvelopeField::ModuleLength, std::uint64_t { 0 } - 1'000);
    writeField(bytes, EnvelopeField::PayloadLength, 1'000 + parts);
    remac(bytes, key);
    CHECK(errorOf(isoline::cache::verifyObject(key, bytes, permissive)) == ObjectError::LengthMismatch);
    CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, permissive))
          == ObjectError::LengthMismatch);
}

TEST_CASE("Envelope.refusesNonZeroReserved")
{
    auto const key = keyOf(12);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    for (auto const& row: EnvelopeFields)
    {
        if (row.use != EnvelopeFieldUse::Reserved)
            continue;
        for (auto const index: std::views::iota(row.offset, row.offset + row.bytes))
        {
            CAPTURE(index);
            auto bytes = copyOf(sealed);
            bytes[index] = std::byte { 0x01 };
            remac(bytes, key);
            CHECK(errorOf(isoline::cache::verifyObject(key, bytes, ObjectLimits {}))
                  == ObjectError::NonZeroReserved);
            CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, ObjectLimits {}))
                  == ObjectError::NonZeroReserved);
        }
    }
}

TEST_CASE("Envelope.refusesUnknownVersionAndSource")
{
    auto const key = keyOf(13);
    auto const core = isoline::cache::sealObject(key, coreContents());
    auto const embedded = isoline::cache::sealObject(key, embeddedContents());

    // A version on either side of this build's: an older object is refused as a newer one is, never migrated.
    for (auto const other:
         { isoline::cache::ObjectFormatVersion - 1, isoline::cache::ObjectFormatVersion + 1 })
    {
        INFO("version " << other);
        auto version = copyOf(core);
        writeField(version, EnvelopeField::Version, other);
        remac(version, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, version, ObjectLimits {}))
              == ObjectError::UnsupportedFormatVersion);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(version, ObjectLimits {}))
              == ObjectError::UnsupportedFormatVersion);
    }

    struct SourceRow
    {
        std::string_view name;
        VerifiedObject const* object;
        EnvelopeField field;
        std::uint64_t value;
    };
    auto const rows = std::to_array<SourceRow>({
        { "kind 2", &core, EnvelopeField::SourceKind, 2 },
        { "kind 255", &core, EnvelopeField::SourceKind, 255 },
        { "kind 1 with module bytes", &core, EnvelopeField::SourceKind, 1 },
        { "kind 0 without module bytes", &embedded, EnvelopeField::SourceKind, 0 },
        { "kind 0 with an ordinal", &core, EnvelopeField::Ordinal, 1 },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto bytes = copyOf(*row.object);
        writeField(bytes, row.field, row.value);
        remac(bytes, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, bytes, ObjectLimits {})) == ObjectError::BadSource);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, ObjectLimits {}))
              == ObjectError::BadSource);
    }

    // Kind 0 with ordinal 0 but no module bytes: the missing module is what refuses it, not the ordinal.
    auto noModule = copyOf(embedded);
    writeField(noModule, EnvelopeField::SourceKind, 0);
    writeField(noModule, EnvelopeField::Ordinal, 0);
    remac(noModule, key);
    CHECK(errorOf(isoline::cache::verifyObject(key, noModule, ObjectLimits {})) == ObjectError::BadSource);
    CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(noModule, ObjectLimits {}))
          == ObjectError::BadSource);
}

TEST_CASE("Envelope.refusesThePreviousFormatVersion")
{
    // The context slot imports (the envelope's list and the ContextSlots section, #576) are what version 9
    // objects do not have, so this build writes a version past it and refuses an object of it, verified or
    // trusted, rather than reading its sections as its own.
    constexpr auto PreviousVersion = std::uint32_t { 9 };
    CHECK(isoline::cache::ObjectFormatVersion == PreviousVersion + 1);
    auto const key = keyOf(17);
    auto previous = copyOf(isoline::cache::sealObject(key, coreContents()));
    writeField(previous, EnvelopeField::Version, PreviousVersion);
    remac(previous, key);
    CHECK(errorOf(isoline::cache::verifyObject(key, previous, ObjectLimits {}))
          == ObjectError::UnsupportedFormatVersion);
    CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(previous, ObjectLimits {}))
          == ObjectError::UnsupportedFormatVersion);
}

TEST_CASE("Envelope.refusesModuleBytesThatDoNotMatchTheHash")
{
    auto const key = keyOf(14);
    auto const contents = coreContents();
    auto const sealed = isoline::cache::sealObject(key, contents);
    auto const identityBytes = isoline::cache::encodeIdentity(contents.identity).size();
    for (auto const index: { std::size_t { 0 }, ThreeFunctionModule.size() - 1 })
    {
        CAPTURE(index);
        auto bytes = copyOf(sealed);
        bytes[EnvelopeHeaderBytes + identityBytes + index] ^= std::byte { 0x01 };
        remac(bytes, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, bytes, ObjectLimits {}))
              == ObjectError::ModuleHashMismatch);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, ObjectLimits {}))
              == ObjectError::ModuleHashMismatch);
    }
}

TEST_CASE("Envelope.trustedChannelChecksStructure")
{
    auto const key = keyOf(15);
    for (auto const& contents: { coreContents(), embeddedContents() })
    {
        auto const sealed = isoline::cache::sealObject(key, contents);
        auto const accepted = isoline::cache::acceptFromTrustedChannel(copyOf(sealed), ObjectLimits {});
        REQUIRE(accepted.has_value());
        checkViewHolds(accepted->view(), contents);
        CHECK(accepted->view().key == sealed.view().key);
        CHECK(accepted->view().keyId == key.id());
        CHECK(accepted->view().build == buildIdentity());

        auto truncated = copyOf(sealed);
        truncated.pop_back();
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(truncated, ObjectLimits {}))
              == ObjectError::Truncated);
        auto const shortest = std::vector<std::byte>(EnvelopeOverheadBytes - 1);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(shortest, ObjectLimits {}))
              == ObjectError::Truncated);
    }
}

TEST_CASE("Envelope.parseObjectRefusesBytesBeyondTheStatedLengths")
{
    // A parse is given exactly one object's bytes: the object followed by more bytes does not add up to its
    // stated lengths and is refused (its prefix, the object itself, parses), and one byte short is truncated.
    auto const key = keyOf(16);
    auto const sealed = isoline::cache::sealObject(key, coreContents());
    auto larger = copyOf(sealed);
    larger.resize(larger.size() + 64);
    auto const prefix = std::span<std::byte const> { larger }.first(sealed.bytes().size());
    CHECK(std::ranges::equal(prefix, sealed.bytes()));
    CHECK(isoline::cache::detail::parseObject(prefix, ObjectLimits {}).has_value());
    CHECK(errorOf(isoline::cache::detail::parseObject(larger, ObjectLimits {}))
          == ObjectError::LengthMismatch);
    auto const shorter = std::span<std::byte const> { larger }.first(sealed.bytes().size() - 1);
    CHECK(errorOf(isoline::cache::detail::parseObject(shorter, ObjectLimits {})) == ObjectError::Truncated);
}

TEST_CASE("Envelope.aMovedFromObjectHasAnEmptyView")
{
    auto const key = keyOf(18);
    // The sources are read through pointers: a moved-from object is exactly what is under test.
    auto first = isoline::cache::sealObject(key, coreContents());
    auto const* const movedFrom = &first;
    auto const second = std::move(first);
    CHECK(movedFrom->bytes().empty());
    CHECK(movedFrom->view().payload.empty());
    CHECK(movedFrom->view().moduleBytes.empty());
    CHECK_FALSE(second.view().payload.empty());

    auto third = isoline::cache::sealObject(key, embeddedContents());
    auto fourth = isoline::cache::sealObject(key, coreContents());
    auto const* const assignedFrom = &fourth;
    third = std::move(fourth);
    CHECK(assignedFrom->bytes().empty());
    CHECK(assignedFrom->view().payload.empty());
    CHECK(third.view().payload.data() >= third.bytes().data());

    auto channel = isoline::cache::acceptFromTrustedChannel(copyOf(second), ObjectLimits {});
    REQUIRE(channel.has_value());
    auto const* const receivedFrom = &*channel;
    auto const received = std::move(*channel);
    CHECK(receivedFrom->view().payload.empty());
    CHECK_FALSE(received.view().payload.empty());

    auto other = isoline::cache::acceptFromTrustedChannel(copyOf(second), ObjectLimits {});
    REQUIRE(other.has_value());
    auto const* const otherFrom = &*other;
    auto assigned = std::move(*channel);
    assigned = std::move(*other);
    CHECK(otherFrom->view().payload.empty());
    CHECK_FALSE(assigned.view().payload.empty());
}

TEST_CASE("Envelope.sealRefusesModuleBytesOfAnotherModule", "[.precondition]")
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto contents = coreContents();
    contents.source = CoreModuleSource { .moduleHash = Digest {} };
    [[maybe_unused]] auto const sealed = isoline::cache::sealObject(keyOf(17), std::move(contents));
    FAIL("the seal went on past its precondition");
}

TEST_CASE("Envelope.sealRefusesANonCanonicalIdentity", "[.precondition]")
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto contents = coreContents();
    // A reference engine has no guard layout: identityOf() never builds this.
    contents.identity = isoline::api::EngineIdentity {};
    contents.identity.guardLayout = isoline::runtime::MemoryLayout {};
    [[maybe_unused]] auto const sealed = isoline::cache::sealObject(keyOf(21), std::move(contents));
    FAIL("the seal went on past its precondition");
}

TEST_CASE("Envelope.sealRefusesAPayloadNoReaderWouldAccept", "[.precondition]")
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto contents = coreContents();
    contents.payload.resize(ObjectLimits {}.maxObjectBytes + 1);
    [[maybe_unused]] auto const sealed = isoline::cache::sealObject(keyOf(19), std::move(contents));
    FAIL("the seal went on past its precondition");
}

TEST_CASE("Envelope.sealRefusesWhatItsLimitsRefuse", "[.precondition]")
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto contents = coreContents();
    auto limits = ObjectLimits {};
    limits.maxObjectBytes = isoline::cache::EnvelopeOverheadBytes;
    [[maybe_unused]] auto const sealed = isoline::cache::sealObject(keyOf(20), std::move(contents), limits);
    FAIL("the seal went on past its precondition");
}

TEST_CASE("Envelope.contentsFitTheLimitsExactlyWhenTheirSealedObjectDoes")
{
    // fitsWithin(contents) is the check to make before sealObject(): it agrees with the sealed object's
    // own, at the boundary of each limit.
    auto const key = keyOf(4);
    for (auto const& contents: { coreContents(), listedContents(), embeddedContents() })
    {
        auto const sealed = isoline::cache::sealObject(key, contents);
        auto const identityBytes = isoline::cache::encodeIdentity(contents.identity).size();
        for (auto const delta: { -1, 0, 1 })
        {
            auto objectLimit = ObjectLimits {};
            objectLimit.maxObjectBytes =
                static_cast<std::uint64_t>(static_cast<std::int64_t>(sealed.bytes().size()) + delta);
            auto identityLimit = ObjectLimits {};
            identityLimit.maxIdentityBytes =
                static_cast<std::uint32_t>(static_cast<std::int64_t>(identityBytes) + delta);
            for (auto const& limits: { objectLimit, identityLimit })
            {
                CHECK(isoline::cache::fitsWithin(contents, limits) == (delta >= 0));
                CHECK(isoline::cache::fitsWithin(sealed, limits) == (delta >= 0));
            }
        }
    }
}

TEST_CASE("Envelope.contextSlotsRoundTrip")
{
    auto const key = keyOf(22);
    auto const contents = listedContents();
    auto const sealed = isoline::cache::sealObject(key, contents);
    checkViewHolds(sealed.view(), contents);
    auto const alone = isoline::cache::sealObject(key, coreContents());
    CHECK(sealed.view().key != alone.view().key);
    CHECK(readField(sealed.bytes(), EnvelopeField::ContextSlotsLength) == 16);
    CHECK_FALSE(isoline::cache::isTorn(sealed.bytes()));
    auto const verified = isoline::cache::verifyObject(key, copyOf(sealed), ObjectLimits {});
    REQUIRE(verified.has_value());
    checkViewHolds(verified->view(), contents);
    CHECK(verified->view().key == deriveKey(key.id(), contents.source, buildIdentity(), contents.identity));
    auto const accepted = isoline::cache::acceptFromTrustedChannel(copyOf(sealed), ObjectLimits {});
    REQUIRE(accepted.has_value());
    checkViewHolds(accepted->view(), contents);
}

TEST_CASE("Envelope.refusesHostileContextSlots")
{
    // The list of an object whose MAC a hostile key holder made, or that a hostile channel delivered.
    auto const key = keyOf(23);
    auto const sealed = isoline::cache::sealObject(key, listedContents());
    auto const listAt =
        EnvelopeHeaderBytes + isoline::cache::encodeIdentity(listedContents().identity).size();
    auto const checkRefused = [&](std::vector<std::byte> bytes, ObjectError error) {
        remac(bytes, key);
        CHECK(errorOf(isoline::cache::verifyObject(key, bytes, ObjectLimits {})) == error);
        CHECK(errorOf(isoline::cache::acceptFromTrustedChannel(bytes, ObjectLimits {})) == error);
    };

    struct ByteRow
    {
        std::string_view name;
        std::size_t offset; ///< Into the list: imports 3 and 5, of 8 bytes each.
        std::uint8_t value;
    };
    auto const rows = std::to_array<ByteRow>({
        { "out of order", 0, 6 },
        { "repeated", 0, 5 },
        { "a direction past the last", 4, 2 },
        { "a width past the last", 5, 2 },
        { "a slot past the last", 6, 2 },
        { "a last byte that is not zero", 7, 1 },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto bytes = copyOf(sealed);
        bytes[listAt + row.offset] = std::byte { row.value };
        checkRefused(std::move(bytes), ObjectError::BadSource);
    }

    // Longer than the bytes left, shorter than the list, and ending inside an import.
    auto const withLengths = [&](std::uint64_t slots, std::uint64_t payload) {
        auto bytes = copyOf(sealed);
        writeField(bytes, EnvelopeField::ContextSlotsLength, slots);
        writeField(bytes, EnvelopeField::PayloadLength, payload);
        return bytes;
    };
    auto const payload = sealed.view().payload.size();
    checkRefused(withLengths(0xFFFF'FFF8, payload), ObjectError::Truncated);
    checkRefused(withLengths(24, payload), ObjectError::Truncated);
    checkRefused(withLengths(8, payload), ObjectError::LengthMismatch);
    checkRefused(withLengths(12, payload + 4), ObjectError::LengthMismatch);

    // An embedded core module's list is in its payload alone.
    auto embedded = copyOf(isoline::cache::sealObject(key, embeddedContents()));
    writeField(embedded, EnvelopeField::ContextSlotsLength, 8);
    writeField(embedded, EnvelopeField::PayloadLength, 1);
    checkRefused(std::move(embedded), ObjectError::BadSource);
}

TEST_CASE("Envelope.fitsWithinChecksTheContextSlots")
{
    // What sealObject() would refuse as a contract violation is answered with a value here.
    CHECK(isoline::cache::fitsWithin(listedContents(), ObjectLimits {}));
    auto const fitsWith = [](auto const& change) {
        auto contents = listedContents();
        change(std::get<CoreModuleSource>(contents.source).contextSlots);
        return isoline::cache::fitsWithin(contents, ObjectLimits {});
    };
    CHECK_FALSE(fitsWith([](auto& list) { std::ranges::reverse(list); }));
    CHECK_FALSE(fitsWith([](auto& list) { list[1] = list[0]; }));
    CHECK_FALSE(fitsWith([](auto& list) { list[1].access.slot = 2; }));
}

TEST_CASE("Envelope.sealRefusesContextSlotsOutOfOrder", "[.precondition]")
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto contents = listedContents();
    std::ranges::reverse(std::get<CoreModuleSource>(contents.source).contextSlots);
    [[maybe_unused]] auto const sealed = isoline::cache::sealObject(keyOf(24), std::move(contents));
    FAIL("the seal went on past its precondition");
}
