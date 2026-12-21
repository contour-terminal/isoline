// SPDX-License-Identifier: Apache-2.0
#pragma once

// The wit-parser ui corpus tests the reader does not run as wit-parser does (tests/wit/corpus/MANIFEST), one
// row each, with the reason: anything the corpus runner sees differ without a row here fails it, and a row
// whose test now agrees fails it too (a stale row).

#include <array>
#include <cstdint>
#include <string_view>

namespace isoline::wit::testing
{

/// Why a corpus test is skipped (P14a Task 5).
enum class SkipKind : uint8_t
{
    Gated, ///< It needs a feature gated in the component model (🔧, 🧵, 🪺); the detail names it.
    WitParserExtension, ///< It uses or checks what wit-parser does beyond WIT.md at the component model's
                        ///< pin.
    Drift,              ///< The corpus follows a newer component model than P11's pin (CM 1a743de6).
};

/// One skipped test.
struct SkipRow
{
    std::string_view test;   ///< The test, as MANIFEST names it.
    SkipKind kind;           ///< Why.
    std::string_view detail; ///< What exactly: the feature, the extension's name, or the drifted item.
};

/// The gate checks wit-parser makes and D2 of the P14a plan does not: an ungated item inherits its
/// container's gate, gates' compatibility is not enforced, and a `@since` is not checked against its
/// package's version.
inline constexpr std::string_view GateChecks =
    "gate compatibility and @since versions (P14a D2: not enforced)";

/// wit-parser's elaboration check that an exported interface's transitive imports do not conflict with the
/// world's exports; the reader elaborates without it, and P11's validator refuses such a component.
inline constexpr std::string_view ElaborationCheck = "transitive import/export conflicts of a world";

/// The skipped tests, sorted by test.
inline constexpr auto SkipRows = std::to_array<SkipRow>({
    { .test = "accessors.wit", .kind = SkipKind::Drift, .detail = "[get]/[set] accessor functions" },
    { .test = "include-accessor-pair.wit",
      .kind = SkipKind::Drift,
      .detail = "[get]/[set] accessor functions" },
    { .test = "kinds-of-deps",
      .kind = SkipKind::WitParserExtension,
      .detail = "binary WIT (.wat, .wasm) dependencies" },
    { .test = "parse-fail/bad-gate3.wit", .kind = SkipKind::WitParserExtension, .detail = GateChecks },
    { .test = "parse-fail/bad-gate4.wit", .kind = SkipKind::WitParserExtension, .detail = GateChecks },
    { .test = "parse-fail/bad-gate5.wit", .kind = SkipKind::WitParserExtension, .detail = GateChecks },
    { .test = "parse-fail/bad-since-on-include.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = GateChecks },
    { .test = "parse-fail/bad-since-on-interface.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = GateChecks },
    { .test = "parse-fail/bad-since-on-type.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = GateChecks },
    { .test = "parse-fail/bad-since-on-world-import.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = GateChecks },
    { .test = "parse-fail/bad-since-on-world.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = GateChecks },
    { .test = "parse-fail/import-and-export1.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = ElaborationCheck },
    { .test = "parse-fail/import-and-export2.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = ElaborationCheck },
    { .test = "parse-fail/import-and-export3.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = ElaborationCheck },
    { .test = "parse-fail/import-and-export4.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = ElaborationCheck },
    { .test = "parse-fail/import-and-export5.wit",
      .kind = SkipKind::WitParserExtension,
      .detail = ElaborationCheck },
    { .test = "parse-fail/multiple-package-docs",
      .kind = SkipKind::WitParserExtension,
      .detail = "doc comments on one `package` declaration of a package only" },
    { .test = "simple-wasm-text.wat",
      .kind = SkipKind::WitParserExtension,
      .detail = "binary WIT (.wat) input" },
    { .test = "types.wit", .kind = SkipKind::Gated, .detail = "🔧 fixed-length lists" },
});

} // namespace isoline::wit::testing
