// SPDX-License-Identifier: Apache-2.0
// isoline_component_decode_fuzzer: decodes each input as a component, encodes it back, validates it with the
// fake core validator and plans it (ComponentFuzzTargets.hpp's runDecode()). A broken oracle is a finding; so
// is a crash, a sanitizer report, or growth past libFuzzer's -rss_limit_mb or -timeout, since the target
// holds what its caps allow.
#include "ComponentFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_component_decode_fuzzer",
    .run = &isoline::fuzz::component::runDecode,
};
