// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/KeyId.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/ObjectError.hpp>

namespace isoline::cache
{

/// The format version this build writes and reads (D7). Any change to the envelope bumps it; an object of
/// another version is refused, never migrated.
inline constexpr auto ObjectFormatVersion = std::uint32_t { 1 };

/// The fixed fields of an object's envelope (D7), in the order they lie in it. The enumerators are the rows
/// of EnvelopeFields, in the same order; adding a field is adding an enumerator here and a row there (and
/// bumping ObjectFormatVersion).
enum class EnvelopeField : std::uint8_t
{
    Magic,          ///< `\0ISOLINE`.
    Version,        ///< ObjectFormatVersion.
    Reserved0,      ///< Zero.
    KeyId,          ///< The id of the key the object is sealed with.
    CacheKey,       ///< The key of the cache entry it is.
    SourceKind,     ///< 0 a core module, 1 a component's embedded core module.
    Reserved1,      ///< Zero.
    Ordinal,        ///< The embedded module's ordinal; 0 for a core module.
    SourceHash,     ///< The module's hash, or the component's.
    BuildIdentity,  ///< The build that compiled the payload.
    IdentityLength, ///< I: the length of the encoded engine identity.
    Reserved2,      ///< Zero.
    ModuleLength,   ///< M: the length of the module bytes.
    PayloadLength,  ///< P: the length of the payload.
};

/// The last EnvelopeField.
inline constexpr auto LastEnvelopeField = EnvelopeField::PayloadLength;

/// What a fixed field holds: a value, or zero bytes kept for a later version.
enum class EnvelopeFieldUse : std::uint8_t
{
    Value,    ///< A value the reader decodes.
    Reserved, ///< Zero; any other byte refuses the object.
};

/// One fixed field of the envelope: where it lies and how long it is. Little-endian where it is a number.
struct EnvelopeFieldRow
{
    EnvelopeField field;   ///< The field; equal to the row's index.
    std::string_view name; ///< Its name, as docs/cache.md prints it.
    std::size_t offset;    ///< Its first byte's offset from the start of the object.
    std::size_t bytes;     ///< Its length in bytes.
    EnvelopeFieldUse use;  ///< Whether it holds a value or must be zero.
};

/// The envelope's fixed fields (D7): the one table the writer, the reader and the documentation lint use.
inline constexpr auto EnvelopeFields = std::to_array<EnvelopeFieldRow>({
    { EnvelopeField::Magic, "magic", 0, 8, EnvelopeFieldUse::Value },
    { EnvelopeField::Version, "format version", 8, 4, EnvelopeFieldUse::Value },
    { EnvelopeField::Reserved0, "reserved", 12, 4, EnvelopeFieldUse::Reserved },
    { EnvelopeField::KeyId, "key id", 16, 8, EnvelopeFieldUse::Value },
    { EnvelopeField::CacheKey, "cache key", 24, 32, EnvelopeFieldUse::Value },
    { EnvelopeField::SourceKind, "source kind", 56, 1, EnvelopeFieldUse::Value },
    { EnvelopeField::Reserved1, "reserved", 57, 3, EnvelopeFieldUse::Reserved },
    { EnvelopeField::Ordinal, "ordinal", 60, 4, EnvelopeFieldUse::Value },
    { EnvelopeField::SourceHash, "source hash", 64, 32, EnvelopeFieldUse::Value },
    { EnvelopeField::BuildIdentity, "build identity", 96, 32, EnvelopeFieldUse::Value },
    { EnvelopeField::IdentityLength, "identity length I", 128, 4, EnvelopeFieldUse::Value },
    { EnvelopeField::Reserved2, "reserved", 132, 4, EnvelopeFieldUse::Reserved },
    { EnvelopeField::ModuleLength, "module length M", 136, 8, EnvelopeFieldUse::Value },
    { EnvelopeField::PayloadLength, "payload length P", 144, 8, EnvelopeFieldUse::Value },
});

static_assert(EnvelopeFields.size() == static_cast<std::size_t>(std::to_underlying(LastEnvelopeField)) + 1
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, EnvelopeFields.size()),
                                         [](std::size_t index) {
                                             return static_cast<std::size_t>(
                                                        std::to_underlying(EnvelopeFields[index].field))
                                                    == index;
                                         }),
              "EnvelopeFields must hold one row per EnvelopeField, at the index of its enumerator");
static_assert(EnvelopeFields.front().offset == 0
                  && std::ranges::all_of(std::views::iota(std::size_t { 1 }, EnvelopeFields.size()),
                                         [](std::size_t index) {
                                             return EnvelopeFields[index].offset
                                                    == EnvelopeFields[index - 1].offset
                                                           + EnvelopeFields[index - 1].bytes;
                                         }),
              "EnvelopeFields must tile the header: each field begins where the one before it ends");

/// @param field A fixed field.
/// @return Its row in EnvelopeFields.
[[nodiscard]] constexpr EnvelopeFieldRow const& rowOf(EnvelopeField field) noexcept
{
    return EnvelopeFields[static_cast<std::size_t>(field)];
}

/// The bytes of the fixed fields: where the encoded identity begins.
inline constexpr auto EnvelopeHeaderBytes = rowOf(LastEnvelopeField).offset + rowOf(LastEnvelopeField).bytes;

/// The bytes of the MAC that ends every object.
inline constexpr auto EnvelopeMacBytes = sizeof(Digest);

/// The bytes of an object with no identity, module or payload: the least any object can be.
inline constexpr auto EnvelopeOverheadBytes = EnvelopeHeaderBytes + EnvelopeMacBytes;

/// What every object begins with: `\0ISOLINE`.
inline constexpr auto ObjectMagic = std::to_array<std::byte>({ std::byte { 0x00 },
                                                               std::byte { 'I' },
                                                               std::byte { 'S' },
                                                               std::byte { 'O' },
                                                               std::byte { 'L' },
                                                               std::byte { 'I' },
                                                               std::byte { 'N' },
                                                               std::byte { 'E' } });
static_assert(ObjectMagic.size() == rowOf(EnvelopeField::Magic).bytes);

/// The largest objects, identities and modules an object is read with. An object is refused for its size
/// before any of it is decoded, and each stated length is held to its cap before it is used.
struct ObjectLimits
{
    std::uint64_t maxObjectBytes = std::uint64_t { 256 } << 20; ///< The largest object, everything included.
    std::uint32_t maxIdentityBytes = 4'096;                     ///< The largest encoded engine identity.
    /// The largest module; the engine's LoadLimits::maxModuleBytes default (api/Engine.hpp), which this
    /// engine-free target cannot include.
    std::uint64_t maxModuleBytes = std::uint64_t { 64 } << 20;
};

/// What the key holder seals; the cache key, key id and build identity are derived inside sealObject (M8).
struct ObjectContents
{
    ModuleSource source;                    ///< What the payload was compiled from.
    api::EngineIdentity identity;           ///< The engine it was compiled for.
    std::span<std::byte const> moduleBytes; ///< The core module's bytes; empty for an embedded core module.
    std::vector<std::byte> payload;         ///< The compiled code, opaque to the cache.
};

/// An object's fields, as its bytes hold them. The spans point into the bytes of the object it views.
struct ObjectView
{
    CacheKey key;                           ///< The cache key it is sealed under.
    KeyId keyId;                            ///< The id of the key it is sealed with.
    ModuleSource source;                    ///< What the payload was compiled from.
    BuildIdentity build;                    ///< The build that compiled it.
    api::EngineIdentity identity;           ///< The engine it was compiled for.
    std::span<std::byte const> moduleBytes; ///< The core module's bytes; empty for an embedded core module.
    std::span<std::byte const> payload;     ///< The compiled code, opaque to the cache.
};

class VerifiedObject;
class TrustedChannelObject;

namespace detail
{
    /// A non-owning reference to the callable that decodes an encoded engine identity: decodeIdentity(), or a
    /// test's counting stand-in. It does not allocate, and the callable must outlive the call it is passed
    /// to.
    class IdentityDecoder
    {
      public:
        /// What a decoder returns.
        using Result = std::expected<api::EngineIdentity, ObjectError>;

        /// Refers to @p callable, an lvalue that stays alive while this reference is used.
        /// @param callable Called with the encoded identity's bytes.
        template <typename Callable>
            requires(!std::is_same_v<std::remove_cvref_t<Callable>, IdentityDecoder>
                     && std::is_invocable_r_v<Result, Callable const&, std::span<std::byte const>>)
        explicit IdentityDecoder(Callable& callable) noexcept:
            _callable { std::addressof(callable) },
            _call { [](void const* target, std::span<std::byte const> bytes) -> Result {
                return (*static_cast<Callable const*>(target))(bytes);
            } }
        {
        }

        /// Decodes @p bytes through the callable this refers to.
        /// @param bytes The encoded identity.
        /// @return The identity, or why it is none.
        [[nodiscard]] Result operator()(std::span<std::byte const> bytes) const
        {
            return _call(_callable, bytes);
        }

      private:
        void const* _callable;                                    ///< The callable.
        Result (*_call)(void const*, std::span<std::byte const>); ///< Calls _callable.
    };

    /// sealObject() under a build given rather than this one's: what sealObject() and the test helper
    /// testing::sealObjectWithBuild() share.
    /// @param key The key holder's key.
    /// @param contents What to seal.
    /// @param build The build the object claims to come from.
    /// @param limits What a verifier of the object reads it with; an object past them is a contract
    /// violation.
    /// @return The object.
    [[nodiscard]] VerifiedObject sealObject(MacKey const& key,
                                            ObjectContents contents,
                                            BuildIdentity build,
                                            ObjectLimits limits);

    /// verifyObject() with the identity decoded by @p decode, so that a test can count the decodes.
    [[nodiscard]] std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key,
                                                                          std::vector<std::byte> bytes,
                                                                          ObjectLimits limits,
                                                                          IdentityDecoder decode);
} // namespace detail

/// An object whose MAC verified under the key holder's key, and whose structure was checked after: the only
/// object a key holder loads. Move-only (a moved vector keeps its buffer, so the view's spans move with it);
/// only verifyObject() and sealObject() make one.
class VerifiedObject
{
  public:
    VerifiedObject(VerifiedObject const&) = delete;
    VerifiedObject& operator=(VerifiedObject const&) = delete;

    /// Takes @p other's bytes, and the view into them; @p other is left with no bytes and an empty view.
    VerifiedObject(VerifiedObject&& other) noexcept:
        _bytes { std::move(other._bytes) }, _view { std::exchange(other._view, ObjectView {}) }
    {
    }

    /// Takes @p other's bytes, and the view into them; @p other is left with no bytes and an empty view.
    /// @return This object.
    VerifiedObject& operator=(VerifiedObject&& other) noexcept
    {
        if (this != &other)
        {
            _bytes = std::move(other._bytes);
            _view = std::exchange(other._view, ObjectView {});
        }
        return *this;
    }

    /// Frees the bytes.
    ~VerifiedObject() = default;

    /// @return The object's bytes, MAC included: what a cache stores and an `.isoline` file holds.
    [[nodiscard]] std::span<std::byte const> bytes() const& noexcept { return _bytes; }

    /// Deleted: the span would dangle once the temporary is gone. Move the object into a variable first.
    [[nodiscard]] std::span<std::byte const> bytes() const&& = delete;

    /// @return The object's fields, pointing into bytes().
    [[nodiscard]] ObjectView const& view() const& noexcept { return _view; }

    /// Deleted: the view would dangle once the temporary is gone. Move the object into a variable first.
    [[nodiscard]] ObjectView const& view() const&& = delete;

    /// Hands the object's bytes over without copying them: the buffer itself moves out.
    /// @return The object's bytes, MAC included. This object is left with no bytes and an empty view.
    [[nodiscard]] std::vector<std::byte> release() &&
    {
        _view = ObjectView {};
        return std::exchange(_bytes, {});
    }

  private:
    /// @param bytes The object's bytes.
    /// @param view Its fields, pointing into @p bytes' buffer.
    VerifiedObject(std::vector<std::byte> bytes, ObjectView view) noexcept:
        _bytes { std::move(bytes) }, _view { view }
    {
    }

    friend VerifiedObject detail::sealObject(MacKey const&, ObjectContents, BuildIdentity, ObjectLimits);
    friend std::expected<VerifiedObject, ObjectError> detail::verifyObject(MacKey const&,
                                                                           std::vector<std::byte>,
                                                                           ObjectLimits,
                                                                           detail::IdentityDecoder);

    std::vector<std::byte> _bytes; ///< The object.
    ObjectView _view;              ///< Its fields, pointing into _bytes.
};

/// An object received over the embedder's verified channel (spec §14 rule 7, D11), whose structure was
/// checked and whose MAC was not: the receiving process holds no key. Move-only; only
/// acceptFromTrustedChannel() makes one. It owns its bytes.
class TrustedChannelObject
{
  public:
    TrustedChannelObject(TrustedChannelObject const&) = delete;
    TrustedChannelObject& operator=(TrustedChannelObject const&) = delete;

    /// Takes @p other's bytes, and the view into them; @p other is left with no bytes and an empty view.
    TrustedChannelObject(TrustedChannelObject&& other) noexcept:
        _bytes { std::move(other._bytes) }, _view { std::exchange(other._view, ObjectView {}) }
    {
    }

    /// Takes @p other's bytes, and the view into them; @p other is left with no bytes and an empty view.
    /// @return This object.
    TrustedChannelObject& operator=(TrustedChannelObject&& other) noexcept
    {
        if (this != &other)
        {
            _bytes = std::move(other._bytes);
            _view = std::exchange(other._view, ObjectView {});
        }
        return *this;
    }

    /// Frees the bytes.
    ~TrustedChannelObject() = default;

    /// @return The object's fields, pointing into the bytes it owns.
    [[nodiscard]] ObjectView const& view() const& noexcept { return _view; }

    /// Deleted: the view would dangle once the temporary is gone. Move the object into a variable first.
    [[nodiscard]] ObjectView const& view() const&& = delete;

  private:
    /// @param bytes The object's bytes.
    /// @param view Its fields, pointing into @p bytes' buffer.
    TrustedChannelObject(std::vector<std::byte> bytes, ObjectView view) noexcept:
        _bytes { std::move(bytes) }, _view { view }
    {
    }

    friend std::expected<TrustedChannelObject, ObjectError> acceptFromTrustedChannel(std::vector<std::byte>,
                                                                                     ObjectLimits);

    std::vector<std::byte> _bytes; ///< The object.
    ObjectView _view;              ///< Its fields, pointing into _bytes.
};

/// Seals @p contents under @p key: derives the cache key from the key's id, the source, this build and the
/// identity (D4), writes the envelope (D7) and MACs it. The module bytes must be those of the source: for
/// a core module non-empty and hashing to its module hash, for an embedded one empty; anything else is a
/// contract violation, and so is an object that the default ObjectLimits, what every shipped reader uses,
/// would refuse.
/// @param key The key holder's key.
/// @param contents What to seal.
/// @return The object.
[[nodiscard]] VerifiedObject sealObject(MacKey const& key, ObjectContents contents);

/// sealObject() for a reader of @p limits rather than the default ones (a Cache configured with its own):
/// an object that @p limits would refuse is the contract violation instead.
/// @param key The key holder's key.
/// @param contents What to seal.
/// @param limits What the object's verifier reads it with.
/// @return The object.
[[nodiscard]] VerifiedObject sealObject(MacKey const& key, ObjectContents contents, ObjectLimits limits);

/// @param object A sealed or verified object.
/// @param limits The caps a verifier reads objects with.
/// @return Whether verifyObject() under @p limits accepts @p object's size and lengths: what a cache
///         configured with @p limits may store and find again.
[[nodiscard]] bool fitsWithin(VerifiedObject const& object, ObjectLimits const& limits) noexcept;

/// Whether sealObject() accepts @p contents under @p limits, which refuses an object that @p limits would
/// not read back: the size check to make, and to answer with a value, before sealing what a user's input
/// decided the size of (a payload compiled from a module).
/// @param contents What would be sealed.
/// @param limits What the object's verifier reads it with.
/// @return Whether the sealed object's size and lengths are within @p limits.
[[nodiscard]] bool fitsWithin(ObjectContents const& contents, ObjectLimits const& limits);

/// Whether @p bytes, an object whose MAC did not verify, is torn rather than tampered with: its header's
/// stated lengths do not sum, with the fixed fields and the MAC, to its size. Reads fixed-offset fields
/// only, and its answer only names the refusal (Cache's MissReason); it never admits an object.
/// @param bytes The object, attacker-controlled.
/// @return True where it holds at least the fixed fields and they frame another size than its own.
[[nodiscard]] bool isTorn(std::span<std::byte const> bytes) noexcept;

/// Checks @p bytes in D7's order: its size against the limit and the least an object can be, the magic,
/// the version, the key id, the MAC in constant time, and only then anything of variable length (the
/// reserved bytes, the lengths, the source, the identity, the module hash). Nothing is decoded before the
/// MAC verifies.
/// @param key The key holder's key.
/// @param bytes The object, attacker-controlled until the MAC verifies.
/// @param limits The caps on the object and its lengths.
/// @return The verified object, or why it is none.
[[nodiscard]] std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key,
                                                                      std::vector<std::byte> bytes,
                                                                      ObjectLimits limits);

/// For a process that received @p bytes over the embedder's verified channel (spec §14 rule 7, D11): checks
/// the structure only, as verifyObject() does after the MAC, with no key.
/// @param bytes The object, as the channel delivered it.
/// @param limits The caps on the object and its lengths.
/// @return The object, or why it is none.
[[nodiscard]] std::expected<TrustedChannelObject, ObjectError> acceptFromTrustedChannel(
    std::vector<std::byte> bytes, ObjectLimits limits);

} // namespace isoline::cache
