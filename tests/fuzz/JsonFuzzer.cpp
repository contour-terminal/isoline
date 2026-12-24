// SPDX-License-Identifier: Apache-2.0
// isoline_json_fuzzer: reads each input as one JSON text, and what it writes of it again
// (DebugFuzzTargets.hpp's runJson()). A crash, a sanitizer report, or growth past libFuzzer's -rss_limit_mb
// or -timeout is a finding too.
#include "ComponentFuzzTargets.hpp"
#include "DebugFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_json_fuzzer",
    .run = &isoline::fuzz::debug::runJson,
};
