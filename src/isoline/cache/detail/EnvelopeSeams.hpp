// SPDX-License-Identifier: Apache-2.0
#pragma once

// The custom-decoder and build seams of the envelope (P8 D11): not installed (isoline_cache's PRIVATE
// sources, outside its header set), so that no embedder seals under another build's identity or makes a
// VerifiedObject without the MAC check. Only cache/Envelope.cpp, the test helper
// testing::sealObjectWithBuild() and tests call them; the lint parse-object-roots holds every caller to its
// roots.

#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/ObjectError.hpp>

namespace isoline::cache::detail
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

/// What makes a VerifiedObject: the one friend of its constructor, so that only the two seams above, whose
/// definitions use it, make one.
struct VerifiedObjectAccess
{
    /// @param bytes The object's bytes, whose MAC verified or which were just sealed.
    /// @param view Its fields, pointing into @p bytes' buffer.
    /// @return The object.
    [[nodiscard]] static VerifiedObject make(std::vector<std::byte> bytes, ObjectView view) noexcept
    {
        return VerifiedObject { std::move(bytes), std::move(view) };
    }
};

} // namespace isoline::cache::detail
