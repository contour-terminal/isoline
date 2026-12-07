# SPDX-License-Identifier: Apache-2.0
#
# The QuickJS conformance guest (docs/javascript-guests.md): the committed quickjs.wasm, built by
# build-guest.sh (maintainer tooling, never by the build), its scripts run on every engine of the build
# (EngineRowTable) and compared with expected/. Label guest, which the test presets leave out (isoline-test-common's filter) while the suite
# is non-blocking: CI's linux-clang-guests job runs it.

add_executable(isoline_quickjs_guest_test QuickJsGuest_test.cpp)
# GuestRun.hpp's guest-lock parser reads guest.lock, which has the benchmark guests' format.
target_link_libraries(isoline_quickjs_guest_test PRIVATE isoline_benchmarks core::platform Catch2::Catch2WithMain)
# api/testing/EngineRows.hpp's guard-page row follows the build's rule (cmake/IsolineOptions.cmake).
target_compile_definitions(isoline_quickjs_guest_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                              ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
isoline_apply_target_policy(isoline_quickjs_guest_test TEST)
math(EXPR isolineQuickJsGuestTimeout "900 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
# A CTest entry per script, from expected/ (QuickJsGuest.scriptTableIsTheGuests holds each file to a row of
# ScriptTable, and each row to a file), so that ctest -j runs the scripts side by side: one section of
# printsTheExpectedOutput each, on every engine it reaches. The other cases are one entry.
add_test(NAME isoline_quickjs_guest_test COMMAND isoline_quickjs_guest_test "~QuickJsGuest.printsTheExpectedOutput")
set_tests_properties(isoline_quickjs_guest_test PROPERTIES LABELS guest TIMEOUT ${isolineQuickJsGuestTimeout})
file(GLOB isolineQuickJsExpected CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/expected/*.txt")
foreach(expected IN LISTS isolineQuickJsExpected)
    get_filename_component(script "${expected}" NAME_WE)
    add_test(NAME isoline_quickjs_guest.${script}
             COMMAND isoline_quickjs_guest_test "QuickJsGuest.printsTheExpectedOutput" -c "${script}.js")
    set_tests_properties(isoline_quickjs_guest.${script} PROPERTIES LABELS guest
                         TIMEOUT ${isolineQuickJsGuestTimeout})
endforeach()
