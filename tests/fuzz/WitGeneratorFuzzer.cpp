// SPDX-License-Identifier: Apache-2.0
// isoline_wit_generator_fuzzer: reads each input as one WIT file, one package, and generates the C++ bindings
// of every world it resolves to, twice (WitFuzzTargets.hpp's runGenerator()). Two different outputs of one
// world are a finding, and so are files not sorted by a unique path; so is a crash, a sanitizer report, or
// growth past libFuzzer's -rss_limit_mb or -timeout.
#include "ComponentFuzzTargets.hpp"
#include "WitFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_wit_generator_fuzzer",
    .run = &isoline::fuzz::wit::runGenerator,
};
