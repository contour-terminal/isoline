// SPDX-License-Identifier: Apache-2.0
// isoline_dwarf_fuzzer: reads all of the debug sections of each input, a Wasm module
// (DebugFuzzTargets.hpp's runDwarf()). A crash, a sanitizer report, or growth past libFuzzer's -rss_limit_mb
// or -timeout is a finding too.
#include "ComponentFuzzTargets.hpp"
#include "DebugFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_dwarf_fuzzer",
    .run = &isoline::fuzz::debug::runDwarf,
};
