// SPDX-License-Identifier: Apache-2.0
// The BTI death helper (P6 Task 12): a process of its own that runs a br_table program sealed with PROT_BTI
// (BtiCodeMemory) and must die by a signal once the program's jump-table pads are stripped. Arm64Hardening.
// landingPadsHoldUnderEnforcement spawns it, under qemu through the kernel's binfmt registration. Which
// signal ends it is not asserted: a BTI fault and a core's other faults differ by core.
//
// Usage: isoline_bti_death_helper padded|padless
//   padded   runs the program as compiled; exits 0 when every target returned its value
//   padless  every bti j replaced by a nop before the seal; the br into a target must fault before exit
// Exits 2 for a usage error, 3 when a program returned what it should not (or a padless one ran at all).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/testing/BtiCodeMemory.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>

namespace
{

using isoline::execution::testing::BtiHelperProgram;

/// A br_table over three targets and its fallback, each returning its own value.
constexpr auto Program = std::string_view { R"((module (func (param i32) (result i32)
  (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
    (return (i32.const 11))) (return (i32.const 12))) (i32.const 13)))
)" };

/// The fixed word of @p form.
[[nodiscard]] uint32_t wordOf(isoline::compiler::arm64::Mnemonic form) noexcept
{
    return isoline::compiler::arm64::patternOf(isoline::compiler::arm64::encodingRow(form)).value;
}

/// Code memory that replaces every bti j word by a nop before @p inner seals it.
class PadStrippingMemory final: public isoline::execution::ICodeMemory
{
  public:
    explicit PadStrippingMemory(isoline::execution::ICodeMemory& inner) noexcept: _inner { &inner } {}

    [[nodiscard]] std::expected<std::unique_ptr<isoline::execution::ISealedCode>,
                                isoline::execution::CodeMemoryError>
    seal(std::span<std::byte const> bytes) override
    {
        auto stripped = std::vector<std::byte>(bytes.begin(), bytes.end());
        auto const pad = wordOf(isoline::compiler::arm64::Mnemonic::BtiJ);
        constexpr auto Nop = uint32_t { 0xD503'201F }; // hint #0
        for (auto const index: std::views::iota(std::size_t { 0 }, stripped.size() / 4))
        {
            auto word = uint32_t { 0 };
            std::memcpy(&word, stripped.data() + (index * 4), sizeof(word));
            if (word == pad)
                std::memcpy(stripped.data() + (index * 4), &Nop, sizeof(Nop));
        }
        return _inner->seal(stripped);
    }

  private:
    isoline::execution::ICodeMemory* _inner;
};

/// Runs @p program: whether every target returned its value.
[[nodiscard]] bool runs(BtiHelperProgram program)
{
    auto bti = isoline::execution::testing::BtiCodeMemory {};
    auto stripping = PadStrippingMemory { bti };
    auto options = isoline::execution::testing::InstanceOptions {};
    options.codeMemory = program == BtiHelperProgram::Padded
                             ? static_cast<isoline::execution::ICodeMemory*>(&bti)
                             : &stripping;
    auto const config = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    auto instance = isoline::execution::testing::CompiledInstance::create(
        isoline::execution::testing::moduleOf(Program), config, std::move(options));
    if (!instance)
        return false;
    auto every = true;
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
    {
        auto const arguments = std::vector<isoline::runtime::Value> { isoline::runtime::I32 { index } };
        auto const expected = std::vector<isoline::runtime::Value> { isoline::runtime::I32 {
            uint32_t { 10 } + std::min(index, uint32_t { 3 }) } };
        auto const called = (*instance)->call(0, arguments);
        every = every && called.has_value() && *called == expected;
    }
    return every;
}

} // namespace

int main(int argc, char** argv)
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    if (arguments.size() != 2)
        return 2;
    auto const mode = std::string_view { arguments[1] };
    if (mode == argumentOf(BtiHelperProgram::Padded))
        return runs(BtiHelperProgram::Padded) ? 0 : 3;
    if (mode == argumentOf(BtiHelperProgram::Padless))
    {
        // Reaching here is the failure: the stripped targets ran.
        [[maybe_unused]] auto const ran = runs(BtiHelperProgram::Padless);
        return 3;
    }
    return 2;
}
