// SPDX-License-Identifier: Apache-2.0
// isoline_symbols_fuzzer: asks for all of the source behind each input, a Wasm module
// (DebugFuzzTargets.hpp's runSymbols()). A crash, a sanitizer report, or growth past libFuzzer's
// -rss_limit_mb or -timeout is a finding too.
#include "ComponentFuzzTargets.hpp"
#include "DebugFuzzTargets.hpp"

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_symbols_fuzzer",
    .run = &isoline::fuzz::debug::runSymbols,
};
