// SPDX-License-Identifier: Apache-2.0
// The hardening helper (P6 Task 12): a process of its own that runs a br_table program and must die by a
// signal where its code breaks what the hardening enforces.
// Arm64Hardening.landingPadsHoldUnderPlatformSealing and Arm64Hardening.misSignedFramesDieWherePacRuns spawn
// it, under qemu through the kernel's binfmt registration. Which signal ends a padless program is not
// asserted: a BTI fault and a core's other faults differ by core.
//
// Usage: isoline_hardening_helper padded|padless|mis-signed|stalled
//   padded      sealed by the system's code memory (PROT_BTI where BTI runs); exits 0 when every target
//               returned its value
//   padless     every bti j replaced by a nop before that seal; the br into a target must fault
//   mis-signed  every paciasp replaced by paciaz (key A, modifier 0, not sp), sealed without PROT_BTI:
//               autiasp fails where PAC runs and the process dies; where every hint is a NOP it exits 0
//   stalled     sleeps until killed: what a runner's deadline is checked against
// Exits 2 for a usage error, 3 when a program returned what it should not (or a padless one ran at all).

#include <isoline/execution/testing/HardeningHelper.hpp>

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>

namespace
{

using isoline::execution::testing::HardeningHelperProgram;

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

/// hint #0.
constexpr auto NopWord = uint32_t { 0xD503'201F };

/// paciaz (hint #24): signs x30 with key A against the modifier 0. Not a BTI landing pad, so the mis-signed
/// program is sealed without PROT_BTI.
constexpr auto PaciazWord = uint32_t { 0xD503'231F };

/// Code memory that replaces every word @p from by @p to before @p inner seals it, asking it to enforce
/// @p branchTargets.
class RewritingMemory final: public isoline::execution::ICodeMemory
{
  public:
    RewritingMemory(isoline::execution::ICodeMemory& inner,
                    uint32_t from,
                    uint32_t to,
                    isoline::execution::BranchTargetEnforcement branchTargets) noexcept:
        _inner { &inner }, _from { from }, _to { to }, _branchTargets { branchTargets }
    {
    }

    [[nodiscard]] std::expected<std::unique_ptr<isoline::execution::ISealedCode>,
                                isoline::execution::CodeMemoryError>
    seal(isoline::execution::SealRequest const& request) override
    {
        auto rewritten = std::vector<std::byte>(request.code.begin(), request.code.end());
        for (auto const index: std::views::iota(std::size_t { 0 }, rewritten.size() / 4))
        {
            auto word = uint32_t { 0 };
            std::memcpy(&word, rewritten.data() + (index * 4), sizeof(word));
            if (word == _from)
                std::memcpy(rewritten.data() + (index * 4), &_to, sizeof(_to));
        }
        auto rewrittenRequest = request;
        rewrittenRequest.code = rewritten;
        rewrittenRequest.branchTargets = _branchTargets;
        return _inner->seal(rewrittenRequest);
    }

  private:
    isoline::execution::ICodeMemory* _inner;
    uint32_t _from;
    uint32_t _to;
    isoline::execution::BranchTargetEnforcement _branchTargets;
};

/// Runs @p program, its code sealed by @p memory: whether every target returned its value.
[[nodiscard]] bool runs(isoline::execution::ICodeMemory& memory)
{
    auto options = isoline::execution::testing::InstanceOptions {};
    options.codeMemory = &memory;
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

/// Runs @p program: whether every target returned its value.
[[nodiscard]] bool runs(HardeningHelperProgram program)
{
    using isoline::compiler::arm64::Mnemonic;
    using isoline::execution::BranchTargetEnforcement;
    auto& system = isoline::execution::testing::systemCodeMemory();
    switch (program)
    {
        case HardeningHelperProgram::Padded: return runs(system);
        case HardeningHelperProgram::Padless: {
            auto stripping =
                RewritingMemory { system, wordOf(Mnemonic::BtiJ), NopWord, BranchTargetEnforcement::ArmBti };
            return runs(stripping);
        }
        case HardeningHelperProgram::MisSigned: {
            auto misSigning = RewritingMemory {
                system, wordOf(Mnemonic::Paciasp), PaciazWord, BranchTargetEnforcement::None
            };
            return runs(misSigning);
        }
        case HardeningHelperProgram::Stalled:
            while (true)
                std::this_thread::sleep_for(std::chrono::seconds { 1 });
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    using isoline::execution::testing::HardeningHelperTable;
    // The deaths the cases expect leave no core file behind (qemu-user writes one into the working
    // directory).
    auto const noCore = rlimit { .rlim_cur = 0, .rlim_max = 0 };
    ::setrlimit(RLIMIT_CORE, &noCore);
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    if (arguments.size() != 2)
        return 2;
    auto const mode = std::string_view { arguments[1] };
    auto const row = std::ranges::find(
        HardeningHelperTable, mode, &isoline::execution::testing::HardeningHelperRow::argument);
    if (row == HardeningHelperTable.end())
        return 2;
    // A padless program reaching its end is the failure: the stripped targets ran.
    auto const ran = runs(row->program);
    return ran && row->program != HardeningHelperProgram::Padless ? 0 : 3;
}
