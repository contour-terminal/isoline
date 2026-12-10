// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <isoline/fiber/FiberSanitizerChoice.hpp>

using isoline::fiber::FiberSanitizerHooks;
using isoline::fiber::HostFiberSanitizerHooks;

namespace
{

/// The hooks the compiler's instrumentation needs: Present where it instruments for AddressSanitizer or
/// ThreadSanitizer (Clang's and GCC 14's spelling, then older GCC's).
#ifdef __has_feature
    #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr auto InstrumentedHooks = FiberSanitizerHooks::Present;
    #else
constexpr auto InstrumentedHooks = FiberSanitizerHooks::Absent;
    #endif
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr auto InstrumentedHooks = FiberSanitizerHooks::Present;
#else
constexpr auto InstrumentedHooks = FiberSanitizerHooks::Absent;
#endif

} // namespace

TEST_CASE("FiberSanitizer.hooksFollowTheInstrumentation")
{
    // ISOLINE_SANITIZE's row and the compiler's flags agree: a sanitized build tells its sanitizer of every
    // switch, and an unsanitized one compiles the hooks to nothing, so that its switch sites call nothing but
    // the switch (D20).
    STATIC_CHECK(HostFiberSanitizerHooks == InstrumentedHooks);
}
