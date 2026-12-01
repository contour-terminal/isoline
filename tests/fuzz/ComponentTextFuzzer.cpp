// SPDX-License-Identifier: Apache-2.0
// isoline_component_text_fuzzer: compiles each input as text whose forms may be components, and decodes and
// encodes back what it compiles to (ComponentFuzzTargets.hpp's runText()). A broken oracle is a finding; so
// is a crash, a sanitizer report, or growth past libFuzzer's -rss_limit_mb or -timeout, since the target
// holds what its caps allow.
#include "ComponentFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_component_text_fuzzer",
    .run = &isoline::fuzz::component::runText,
};
