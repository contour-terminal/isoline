// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/Envelope.hpp>

#include <core/Assert.hpp>
#include <core/ConstantTime.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/detail/ContextSlotEncoding.hpp>
#include <isoline/cache/detail/EnvelopeSeams.hpp>
#include <isoline/cache/detail/ParseObject.hpp>

namespace isoline::cache
{

namespace
{
    /// The source kind of a core module: CoreModuleSource's index in ModuleSource.
    constexpr auto CoreModuleKind = std::uint64_t { 0 };

    /// The source kind of a component's embedded core module: EmbeddedCoreModuleSource's index in
    /// ModuleSource.
    constexpr auto EmbeddedCoreModuleKind = std::uint64_t { 1 };

    static_assert(std::is_same_v<std::variant_alternative_t<CoreModuleKind, ModuleSource>, CoreModuleSource>);
    static_assert(std::is_same_v<std::variant_alternative_t<EmbeddedCoreModuleKind, ModuleSource>,
                                 EmbeddedCoreModuleSource>);

    /// @return The bytes of @p field in @p bytes, which hold at least the header.
    [[nodiscard]] std::span<std::byte const> fieldOf(std::span<std::byte const> bytes,
                                                     EnvelopeField field) noexcept
    {
        auto const& row = rowOf(field);
        return bytes.subspan(row.offset, row.bytes);
    }

    /// @return The little-endian number in @p field of @p bytes, which hold at least the header.
    [[nodiscard]] std::uint64_t readNumber(std::span<std::byte const> bytes, EnvelopeField field) noexcept
    {
        auto value = std::uint64_t { 0 };
        for (auto const& [shift, byte]: std::views::zip(std::views::iota(0U), fieldOf(bytes, field)))
            value |= std::uint64_t { std::to_integer<std::uint8_t>(byte) } << (8U * shift);
        return value;
    }

    /// @return The digest in @p field of @p bytes, which hold at least the header.
    [[nodiscard]] Digest readDigest(std::span<std::byte const> bytes, EnvelopeField field) noexcept
    {
        auto digest = Digest {};
        std::ranges::copy(fieldOf(bytes, field), digest.begin());
        return digest;
    }

    /// @return Whether an object of these part sizes is within @p limits, which also keeps each length within
    /// the width of its field (ObjectLimits' caps are no wider than the fields).
    [[nodiscard]] bool fitsTheLimits(ObjectLimits const& limits,
                                     std::size_t identityBytes,
                                     std::size_t contextSlotBytes,
                                     std::size_t moduleBytes,
                                     std::size_t payloadBytes) noexcept
    {
        return identityBytes <= limits.maxIdentityBytes
               && contextSlotBytes <= std::numeric_limits<std::uint32_t>::max()
               && moduleBytes <= limits.maxModuleBytes && payloadBytes <= limits.maxObjectBytes
               && EnvelopeOverheadBytes + identityBytes + contextSlotBytes + moduleBytes + payloadBytes
                      <= limits.maxObjectBytes;
    }

    /// Writes @p value into @p field of @p out, little-endian.
    void writeNumber(std::span<std::byte> out, EnvelopeField field, std::uint64_t value) noexcept
    {
        auto const& row = rowOf(field);
        for (auto const& [shift, byte]:
             std::views::zip(std::views::iota(0U), out.subspan(row.offset, row.bytes)))
            byte = static_cast<std::byte>((value >> (8U * shift)) & 0xFFU);
    }

    /// Writes @p value into @p field of @p out; @p value is exactly the field's length.
    void writeBytes(std::span<std::byte> out, EnvelopeField field, std::span<std::byte const> value) noexcept
    {
        auto const& row = rowOf(field);
        std::ranges::copy(value.first(row.bytes), out.subspan(row.offset, row.bytes).begin());
    }

    /// @return Whether @p moduleBytes are those @p source names: for a core module non-empty and hashing to
    /// its
    ///         module hash, for an embedded core module none (the caller supplies them at load, D10).
    [[nodiscard]] bool matchesSource(ModuleSource const& source,
                                     std::span<std::byte const> moduleBytes) noexcept
    {
        if (auto const* const core = std::get_if<CoreModuleSource>(&source))
            return !moduleBytes.empty() && hashModule(moduleBytes) == core->moduleHash;
        return moduleBytes.empty();
    }

    /// @return The hash a source names its module by: the module's, or the component's.
    [[nodiscard]] Digest sourceHashOf(ModuleSource const& source) noexcept
    {
        if (auto const* const core = std::get_if<CoreModuleSource>(&source))
            return core->moduleHash;
        return std::get<EmbeddedCoreModuleSource>(source).componentHash;
    }

    /// @return The context slot imports a source names: none for an embedded core module.
    [[nodiscard]] std::span<runtime::ContextSlotImport const> contextSlotsOf(
        ModuleSource const& source) noexcept
    {
        if (auto const* const core = std::get_if<CoreModuleSource>(&source))
            return core->contextSlots;
        return {};
    }

    /// @return The bytes the context slot imports of @p source take in an envelope.
    [[nodiscard]] std::size_t contextSlotBytesOf(ModuleSource const& source) noexcept
    {
        return contextSlotsOf(source).size() * detail::ContextSlotImportBytes;
    }

    /// @return Whether a reader accepts the context slot imports of @p source.
    [[nodiscard]] bool hasReadableContextSlots(ModuleSource const& source)
    {
        return detail::decodeContextSlotImports(detail::encodeContextSlotImports(contextSlotsOf(source)))
            .has_value();
    }

    /// @return The ordinal a source names its module by: 0 for a core module.
    [[nodiscard]] std::uint32_t ordinalOf(ModuleSource const& source) noexcept
    {
        if (auto const* const embedded = std::get_if<EmbeddedCoreModuleSource>(&source))
            return embedded->ordinal;
        return 0;
    }

    /// The checks of D7 that read fixed offsets alone: the size against the limit and the least an object can
    /// be, the magic and the version.
    [[nodiscard]] std::expected<void, ObjectError> checkFixedFields(std::span<std::byte const> bytes,
                                                                    ObjectLimits const& limits) noexcept
    {
        if (bytes.size() > limits.maxObjectBytes)
            return std::unexpected { ObjectError::TooLarge };
        if (bytes.size() < EnvelopeOverheadBytes)
            return std::unexpected { ObjectError::Truncated };
        if (!std::ranges::equal(fieldOf(bytes, EnvelopeField::Magic), ObjectMagic))
            return std::unexpected { ObjectError::BadMagic };
        if (readNumber(bytes, EnvelopeField::Version) != ObjectFormatVersion)
            return std::unexpected { ObjectError::UnsupportedFormatVersion };
        return {};
    }

    /// @return Whether every reserved field of @p bytes is zero.
    [[nodiscard]] bool reservedFieldsAreZero(std::span<std::byte const> bytes) noexcept
    {
        return std::ranges::all_of(EnvelopeFields, [bytes](EnvelopeFieldRow const& row) {
            return row.use != EnvelopeFieldUse::Reserved
                   || std::ranges::all_of(bytes.subspan(row.offset, row.bytes),
                                          [](std::byte byte) { return byte == std::byte { 0 }; });
        });
    }

    /// The variable-length parts' lengths, as the header states them.
    struct Lengths
    {
        std::uint64_t identity;     ///< I.
        std::uint64_t contextSlots; ///< S.
        std::uint64_t module;       ///< M.
        std::uint64_t payload;      ///< P.
    };

    /// @return The stated lengths, each within its cap and summing, with the fixed fields and the MAC, to
    ///         exactly the size of @p bytes; LengthMismatch for a length over its cap, a sum that overflows
    ///         or one short of the size, Truncated for one beyond it.
    [[nodiscard]] std::expected<Lengths, ObjectError> checkLengths(std::span<std::byte const> bytes,
                                                                   ObjectLimits const& limits) noexcept
    {
        auto const lengths = Lengths {
            .identity = readNumber(bytes, EnvelopeField::IdentityLength),
            .contextSlots = readNumber(bytes, EnvelopeField::ContextSlotsLength),
            .module = readNumber(bytes, EnvelopeField::ModuleLength),
            .payload = readNumber(bytes, EnvelopeField::PayloadLength),
        };
        if (lengths.identity > limits.maxIdentityBytes || lengths.module > limits.maxModuleBytes
            || lengths.payload > limits.maxObjectBytes)
            return std::unexpected { ObjectError::LengthMismatch };
        auto total = std::uint64_t { EnvelopeOverheadBytes } + lengths.identity;
        for (auto const length: { lengths.contextSlots, lengths.module, lengths.payload })
        {
            if (length > std::numeric_limits<std::uint64_t>::max() - total)
                return std::unexpected { ObjectError::LengthMismatch };
            total += length;
        }
        if (total > bytes.size())
            return std::unexpected { ObjectError::Truncated };
        if (total < bytes.size())
            return std::unexpected { ObjectError::LengthMismatch };
        return lengths;
    }

    /// @param bytes The object.
    /// @param lengths Its parts' lengths.
    /// @param contextSlots The bytes of its context slot imports.
    /// @return The source the object names: kind 0 a core module, which has module bytes and ordinal 0; kind
    ///         1 an embedded core module, which has neither module bytes nor context slot imports. BadSource
    ///         for any other kind or combination; or what decodeContextSlotImports() refuses.
    [[nodiscard]] std::expected<ModuleSource, ObjectError> decodeSource(
        std::span<std::byte const> bytes, Lengths const& lengths, std::span<std::byte const> contextSlots)
    {
        auto const hash = readDigest(bytes, EnvelopeField::SourceHash);
        auto const ordinal = readNumber(bytes, EnvelopeField::Ordinal);
        switch (readNumber(bytes, EnvelopeField::SourceKind))
        {
            case CoreModuleKind:
                if (lengths.module == 0 || ordinal != 0)
                    return std::unexpected { ObjectError::BadSource };
                return detail::decodeContextSlotImports(contextSlots)
                    .transform([&](std::vector<runtime::ContextSlotImport> imports) {
                        return ModuleSource { CoreModuleSource { .moduleHash = hash,
                                                                 .contextSlots = std::move(imports) } };
                    });
            case EmbeddedCoreModuleKind:
                if (lengths.module != 0 || lengths.contextSlots != 0)
                    return std::unexpected { ObjectError::BadSource };
                return EmbeddedCoreModuleSource { .componentHash = hash,
                                                  .ordinal = static_cast<std::uint32_t>(ordinal) };
            default: return std::unexpected { ObjectError::BadSource };
        }
    }

} // namespace

namespace detail
{
    std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes,
                                                       ObjectLimits limits,
                                                       IdentityDecoder decode)
    {
        if (auto const fixed = checkFixedFields(bytes, limits); !fixed)
            return std::unexpected { fixed.error() };
        if (!reservedFieldsAreZero(bytes))
            return std::unexpected { ObjectError::NonZeroReserved };
        auto const lengths = checkLengths(bytes, limits);
        if (!lengths)
            return std::unexpected { lengths.error() };
        // The lengths sum to the size, so every part lies within the bytes.
        auto const body = bytes.subspan(EnvelopeHeaderBytes, bytes.size() - EnvelopeOverheadBytes);
        auto const identityBytes = body.first(static_cast<std::size_t>(lengths->identity));
        auto const contextSlots =
            body.subspan(identityBytes.size(), static_cast<std::size_t>(lengths->contextSlots));
        auto const moduleBytes = body.subspan(identityBytes.size() + contextSlots.size(),
                                              static_cast<std::size_t>(lengths->module));
        auto const payload = body.last(static_cast<std::size_t>(lengths->payload));

        auto source = decodeSource(bytes, *lengths, contextSlots);
        if (!source)
            return std::unexpected { source.error() };
        auto identity = decode(identityBytes);
        if (!identity)
            return std::unexpected { identity.error() };
        if (!matchesSource(*source, moduleBytes))
            return std::unexpected { ObjectError::ModuleHashMismatch };

        auto keyId = KeyId {};
        std::ranges::copy(fieldOf(bytes, EnvelopeField::KeyId), keyId.begin());
        return ObjectView {
            .key = CacheKey { .value = readDigest(bytes, EnvelopeField::CacheKey) },
            .keyId = keyId,
            .source = std::move(*source),
            .build = BuildIdentity { .value = readDigest(bytes, EnvelopeField::BuildIdentity) },
            .identity = *identity,
            .moduleBytes = moduleBytes,
            .payload = payload,
        };
    }

    std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes, ObjectLimits limits)
    {
        auto const decode = [](std::span<std::byte const> identityBytes) {
            return decodeIdentity(identityBytes);
        };
        return parseObject(bytes, limits, IdentityDecoder { decode });
    }

    VerifiedObject sealObject(MacKey const& key,
                              ObjectContents contents,
                              BuildIdentity build,
                              ObjectLimits limits)
    {
        Require(matchesSource(contents.source, contents.moduleBytes));
        // An identity decodeIdentity() would refuse seals an object no verifier accepts: the entry would be
        // refused, removed and compiled again on every run, silently.
        Require(isCanonicalIdentity(contents.identity));

        auto const identity = encodeIdentity(contents.identity);
        auto const contextSlots = encodeContextSlotImports(contextSlotsOf(contents.source));
        // Nor would a verifier accept a list that is not one.
        Require(hasReadableContextSlots(contents.source));
        // Encode inputs are trusted, so an object no verifier of these limits would accept is a bug of the
        // caller's. The limits also keep each length within its field.
        Require(fitsTheLimits(limits,
                              identity.size(),
                              contextSlots.size(),
                              contents.moduleBytes.size(),
                              contents.payload.size()));
        auto const keyId = key.id();
        auto const cacheKey = deriveKey(keyId, contents.source, build, contents.identity);

        // The fixed fields fill an array of their own, and the object is appended part by part: no field is
        // written through a buffer whose size the optimizer cannot tell from zero (GCC 16 read that as a
        // potential null dereference, #126).
        auto header = std::array<std::byte, EnvelopeHeaderBytes> {};
        writeBytes(header, EnvelopeField::Magic, ObjectMagic);
        writeNumber(header, EnvelopeField::Version, ObjectFormatVersion);
        writeBytes(header, EnvelopeField::KeyId, keyId);
        writeBytes(header, EnvelopeField::CacheKey, cacheKey.value);
        writeNumber(header, EnvelopeField::SourceKind, contents.source.index());
        writeNumber(header, EnvelopeField::Ordinal, ordinalOf(contents.source));
        writeBytes(header, EnvelopeField::SourceHash, sourceHashOf(contents.source));
        writeBytes(header, EnvelopeField::BuildIdentity, build.value);
        writeNumber(header, EnvelopeField::IdentityLength, identity.size());
        writeNumber(header, EnvelopeField::ContextSlotsLength, contextSlots.size());
        writeNumber(header, EnvelopeField::ModuleLength, contents.moduleBytes.size());
        writeNumber(header, EnvelopeField::PayloadLength, contents.payload.size());

        auto bytes = std::vector<std::byte> {};
        bytes.reserve(EnvelopeOverheadBytes + identity.size() + contextSlots.size()
                      + contents.moduleBytes.size() + contents.payload.size());
        bytes.insert(bytes.end(), header.begin(), header.end());
        bytes.insert(bytes.end(), identity.begin(), identity.end());
        bytes.insert(bytes.end(), contextSlots.begin(), contextSlots.end());
        bytes.insert(bytes.end(), contents.moduleBytes.begin(), contents.moduleBytes.end());
        bytes.insert(bytes.end(), contents.payload.begin(), contents.payload.end());
        auto const mac = key.authenticate(bytes);
        bytes.insert(bytes.end(), mac.begin(), mac.end());

        auto const out = std::span<std::byte const> { bytes };
        auto const moduleAt = out.subspan(EnvelopeHeaderBytes + identity.size() + contextSlots.size());
        auto const payloadAt = moduleAt.subspan(contents.moduleBytes.size());

        auto view = ObjectView {
            .key = cacheKey,
            .keyId = keyId,
            .source = std::move(contents.source),
            .build = build,
            .identity = contents.identity,
            .moduleBytes = moduleAt.first(contents.moduleBytes.size()),
            .payload = payloadAt.first(contents.payload.size()),
        };
        return VerifiedObjectAccess::make(std::move(bytes), std::move(view));
    }

    std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key,
                                                            std::vector<std::byte> bytes,
                                                            ObjectLimits limits,
                                                            IdentityDecoder decode)
    {
        // D7's order: fixed-offset reads, the key id, the MAC, and only then anything of variable length.
        auto const object = std::span<std::byte const> { bytes };
        if (auto const fixed = checkFixedFields(object, limits); !fixed)
            return std::unexpected { fixed.error() };
        if (!std::ranges::equal(fieldOf(object, EnvelopeField::KeyId), key.id()))
            return std::unexpected { ObjectError::ForeignKey };
        auto const mac = key.authenticate(object.first(object.size() - EnvelopeMacBytes));
        if (!core::constantTimeEquals(mac, object.last(EnvelopeMacBytes)))
            return std::unexpected { ObjectError::MacMismatch };

        auto view = parseObject(object, limits, decode);
        if (!view)
            return std::unexpected { view.error() };
        // A moved vector keeps its buffer, so the view's spans stay within it.
        return VerifiedObjectAccess::make(std::move(bytes), std::move(*view));
    }
} // namespace detail

VerifiedObject sealObject(MacKey const& key, ObjectContents contents)
{
    return detail::sealObject(key, std::move(contents), buildIdentity(), ObjectLimits {});
}

VerifiedObject sealObject(MacKey const& key, ObjectContents contents, ObjectLimits limits)
{
    return detail::sealObject(key, std::move(contents), buildIdentity(), limits);
}

bool fitsWithin(VerifiedObject const& object, ObjectLimits const& limits) noexcept
{
    auto const& view = object.view();
    auto const contextSlotBytes = contextSlotBytesOf(view.source);
    auto const identityBytes = object.bytes().size() - EnvelopeOverheadBytes - contextSlotBytes
                               - view.moduleBytes.size() - view.payload.size();
    // The parts and the overhead sum to the object's size, which fitsTheLimits() holds to maxObjectBytes.
    return fitsTheLimits(
        limits, identityBytes, contextSlotBytes, view.moduleBytes.size(), view.payload.size());
}

bool fitsWithin(ObjectContents const& contents, ObjectLimits const& limits)
{
    return isCanonicalIdentity(contents.identity) && hasReadableContextSlots(contents.source)
           && fitsTheLimits(limits,
                            encodeIdentity(contents.identity).size(),
                            contextSlotBytesOf(contents.source),
                            contents.moduleBytes.size(),
                            contents.payload.size());
}

bool isTorn(std::span<std::byte const> bytes) noexcept
{
    // Fixed-offset fields only, and only to name a refusal: nothing of variable length is decoded.
    if (bytes.size() < EnvelopeOverheadBytes)
        return false;
    auto total = std::uint64_t { EnvelopeOverheadBytes };
    for (auto const field: { EnvelopeField::IdentityLength,
                             EnvelopeField::ContextSlotsLength,
                             EnvelopeField::ModuleLength,
                             EnvelopeField::PayloadLength })
    {
        auto const length = readNumber(bytes, field);
        if (length > std::numeric_limits<std::uint64_t>::max() - total)
            return true;
        total += length;
    }
    return total != bytes.size();
}

std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key,
                                                        std::vector<std::byte> bytes,
                                                        ObjectLimits limits)
{
    auto const decode = [](std::span<std::byte const> identityBytes) {
        return decodeIdentity(identityBytes);
    };
    return detail::verifyObject(key, std::move(bytes), limits, detail::IdentityDecoder { decode });
}

std::expected<TrustedChannelObject, ObjectError> acceptFromTrustedChannel(std::vector<std::byte> bytes,
                                                                          ObjectLimits limits)
{
    auto view = detail::parseObject(bytes, limits);
    if (!view)
        return std::unexpected { view.error() };
    // A moved vector keeps its buffer, so the view's spans stay within it.
    return TrustedChannelObject { std::move(bytes), std::move(*view) };
}

} // namespace isoline::cache
