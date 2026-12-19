// SPDX-License-Identifier: Apache-2.0
#pragma once
// The maker of ComponentOriginKey for the tests, in a header no installation ships, so that no embedder
// labels its own host function HostOrigin::Component.

#include <isoline/runtime/HostFunction.hpp>

namespace isoline::runtime::testing
{

/// Makes the passkey of the component runtime's own host functions (ComponentOriginKey).
struct ComponentOriginAccess
{
    /// A key to makeHostFunction() of HostOrigin::Component.
    /// @return The key.
    [[nodiscard]] static ComponentOriginKey key() noexcept { return {}; }
};

} // namespace isoline::runtime::testing
