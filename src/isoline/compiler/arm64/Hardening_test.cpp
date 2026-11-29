// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>

using isoline::compiler::arm64::HardeningError;
using isoline::compiler::arm64::hardeningFor;
using isoline::compiler::arm64::IndirectTarget;
using isoline::compiler::arm64::LandingPads;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OsHardeningRow;
using isoline::compiler::arm64::verifyLandingPads;
using isoline::compiler::machine::OperatingSystemAbi;

namespace
{

/// The fixed word of @p form.
[[nodiscard]] uint32_t wordOf(Mnemonic form) noexcept
{
    return isoline::compiler::arm64::patternOf(isoline::compiler::arm64::encodingRow(form)).value;
}

/// @p words as code bytes.
[[nodiscard]] std::vector<std::byte> codeOf(std::span<uint32_t const> words)
{
    auto code = std::vector<std::byte>(words.size() * sizeof(uint32_t));
    std::memcpy(code.data(), words.data(), code.size());
    return code;
}

} // namespace

TEST_CASE("Arm64Hardening.tableCoversEveryAbi")
{
    // One row per ABI; until Task 12 places the pads, none of them asks for any.
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
    {
        CHECK(hardeningFor(abi).abi == abi);
        CHECK(hardeningFor(abi).pads == LandingPads::None);
    }
}

TEST_CASE("Arm64Hardening.verifierChecksEveryTarget")
{
    // Under a Bti row each target's first word must be a pad accepting its branch: bti c and paciasp a call,
    // bti j a jump-table br. Under None nothing is read.
    auto const words = std::to_array<uint32_t>({ wordOf(Mnemonic::BtiC),
                                                 wordOf(Mnemonic::BtiJ),
                                                 wordOf(Mnemonic::Paciasp),
                                                 wordOf(Mnemonic::Csdb) });
    auto const code = codeOf(words);
    auto const bti = OsHardeningRow { .abi = OperatingSystemAbi::SystemV, .pads = LandingPads::Bti };
    using Targets = std::vector<std::pair<uint32_t, IndirectTarget>>;
    auto const verify = [&](Targets const& targets, OsHardeningRow const& row) {
        return verifyLandingPads(code, targets, row);
    };
    CHECK(verify(Targets { { 0, IndirectTarget::FunctionEntry },
                           { 4, IndirectTarget::JumpTableTarget },
                           { 8, IndirectTarget::Trampoline },
                           { 0, IndirectTarget::EntryAdapter } },
                 bti)
              .has_value());
    CHECK(verify(Targets { { 12, IndirectTarget::FunctionEntry } }, bti).error()
          == HardeningError::MissingLandingPad);
    CHECK(verify(Targets { { 4, IndirectTarget::FunctionEntry } }, bti).error()
          == HardeningError::WrongLandingPadKind);
    CHECK(verify(Targets { { 0, IndirectTarget::JumpTableTarget } }, bti).error()
          == HardeningError::WrongLandingPadKind);
    CHECK(verify(Targets { { 8, IndirectTarget::JumpTableTarget } }, bti).error()
          == HardeningError::WrongLandingPadKind);
    CHECK(verify(Targets { { 12, IndirectTarget::FunctionEntry } }, hardeningFor(OperatingSystemAbi::SystemV))
              .has_value());
}
