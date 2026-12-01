// SPDX-License-Identifier: Apache-2.0
// Prints the digest of each module's compiled code (compiler::testing::digestOf()), for every execution mode
// and host ABI, one `file<TAB>mode<TAB>abi<TAB>digest` line each: what the two-process determinism check runs
// twice and compares (CompareRuns.cmake). A second process has another heap and another address-space layout,
// so an ordering that leaks a pointer into the code shows as a different digest.

#include <array>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory_resource>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace
{

using isoline::compiler::machine::OperatingSystemAbi;
using isoline::runtime::ExecutionMode;

/// Why a module's digests were not printed.
enum class DigestRefusal : uint8_t
{
    Unreadable,     ///< Its file could not be read.
    NotText,        ///< It is no module in the text format.
    Invalid,        ///< It does not validate.
    TargetRefused,  ///< The x86-64 target refused a description.
    CompileRefused, ///< The compiler refused it.
};

/// What each DigestRefusal says, in its order.
constexpr auto DigestRefusalTexts = std::to_array<std::string_view>({
    "cannot be read",
    "is no text module",
    "does not validate",
    "has no x86-64 target",
    "does not compile",
});

static_assert(DigestRefusalTexts.size() == std::to_underlying(DigestRefusal::CompileRefused) + 1,
              "DigestRefusalTexts must hold one text per DigestRefusal");

/// The digests of the module in @p path, printed.
/// @return Nothing; or why they were not (the lines printed before stay).
[[nodiscard]] std::expected<void, DigestRefusal> printDigests(std::string const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    auto size = std::error_code {};
    auto const bytesInFile = std::filesystem::file_size(path, size);
    // Sized and read at once, not through istreambuf_iterator: GCC 14 at -O3 reads the iterator's buffer
    // pointers as possible null dereferences (-Wnull-dereference).
    auto text = std::string(size ? 0 : static_cast<std::size_t>(bytesInFile), '\0');
    if (!file || size || !file.read(text.data(), static_cast<std::streamsize>(text.size())))
        return std::unexpected { DigestRefusal::Unreadable };
    auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    if (!bytes)
        return std::unexpected { DigestRefusal::NotText };
    auto const module = isoline::validate::ValidatedModule::load(
        *bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    if (!module)
        return std::unexpected { DigestRefusal::Invalid };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        {
            auto const config =
                isoline::compiler::CompileConfig { isoline::compiler::machine::TargetDescription {
                                                       .architecture =
                                                           isoline::compiler::machine::Architecture::X64,
                                                       .abi = abi,
                                                       .features = {} },
                                                   mode };
            auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
            if (!target)
                return std::unexpected { DigestRefusal::TargetRefused };
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const compiled =
                isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(**module);
            if (!compiled)
                return std::unexpected { DigestRefusal::CompileRefused };
            std::println("{}\t{}\t{}\t{}",
                         path,
                         mode == ExecutionMode::Production ? "production" : "deterministic",
                         abi == OperatingSystemAbi::SystemV ? "systemv" : "windows",
                         isoline::compiler::testing::hexOf(isoline::compiler::testing::digestOf(*compiled)));
        }
    return {};
}

} // namespace

int main(int argc, char const* argv[])
{
    for (auto const* argument: std::span { argv, static_cast<std::size_t>(argc) }.subspan(1))
        if (auto const printed = printDigests(argument); !printed)
        {
            std::println(stderr, "{}: {}", argument, DigestRefusalTexts[std::to_underlying(printed.error())]);
            return 1;
        }
    return 0;
}
