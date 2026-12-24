// SPDX-License-Identifier: Apache-2.0
// isoline_formatter_rules_fuzzer: reads each input as a file of formatter rules, and shows the variables of a
// module by them where one follows (DebugFuzzTargets.hpp's runFormatterRules()). A crash, a sanitizer report,
// or growth past libFuzzer's -rss_limit_mb or -timeout is a finding too.
#include "ComponentFuzzTargets.hpp"
#include "DebugFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_formatter_rules_fuzzer",
    .run = &isoline::fuzz::debug::runFormatterRules,
};
