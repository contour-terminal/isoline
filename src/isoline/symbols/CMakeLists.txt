# SPDX-License-Identifier: Apache-2.0

# The source behind a module's code, isoline::symbols: files, lines, the logical call stack and variables, for a
# debugger's client. A library of its own on isoline::core and isoline::dwarf, so that an embedder that debugs no
# guest never links it; isoline_core never links it back.
add_library(isoline_symbols STATIC)
add_library(isoline::symbols ALIAS isoline_symbols)
target_sources(isoline_symbols
    PRIVATE
        # The headers here are not installed: no public one includes them.
        detail/Characters.cpp
        detail/Characters.hpp
        detail/CodeFunctions.cpp
        detail/CodeFunctions.hpp
        detail/DwarfTarget.cpp
        detail/DwarfTarget.hpp
        detail/DwarfValue.cpp
        detail/DwarfValue.hpp
        detail/Entries.cpp
        detail/Entries.hpp
        detail/ExpressionNumber.cpp
        detail/ExpressionNumber.hpp
        detail/ExpressionOperators.hpp
        detail/ExpressionParser.cpp
        detail/ExpressionParser.hpp
        detail/ExpressionTokens.cpp
        detail/ExpressionTokens.hpp
        detail/ExpressionTree.hpp
        detail/FunctionIndex.cpp
        detail/FunctionIndex.hpp
        detail/FunctionSearch.cpp
        detail/FunctionSearch.hpp
        detail/FunctionUnits.cpp
        detail/FunctionUnits.hpp
        detail/FunctionView.cpp
        detail/FunctionView.hpp
        detail/InlinedCalls.cpp
        detail/InlinedCalls.hpp
        detail/LineIndex.cpp
        detail/LineIndex.hpp
        detail/LinePlaces.cpp
        detail/LinePlaces.hpp
        detail/Names.cpp
        detail/Names.hpp
        detail/PathCover.cpp
        detail/PathCover.hpp
        detail/Place.cpp
        detail/Place.hpp
        detail/QualifiedName.cpp
        detail/QualifiedName.hpp
        detail/ReadMeter.hpp
        detail/RecentlyUsed.hpp
        detail/Scalar.cpp
        detail/Scalar.hpp
        detail/SourceFiles.cpp
        detail/SourceFiles.hpp
        detail/Steps.cpp
        detail/Steps.hpp
        detail/Type.cpp
        detail/Type.hpp
        detail/TypedValue.hpp
        detail/UnitIndex.cpp
        detail/UnitIndex.hpp
        detail/ValueWriter.cpp
        detail/ValueWriter.hpp
        detail/Variables.cpp
        detail/Variables.hpp
        detail/VariableSource.cpp
        detail/VariableSource.hpp
        detail/Wide.cpp
        detail/Wide.hpp
        DwarfSymbols.cpp
        Expression.cpp
        PausedGuestStack.cpp
        SymbolSource.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            DwarfSymbols.hpp
            Expression.hpp
            PausedGuestStack.hpp
            SymbolSource.hpp
            Target.hpp)
target_link_libraries(isoline_symbols PUBLIC isoline::core isoline::dwarf PRIVATE isoline::json)
isoline_apply_target_policy(isoline_symbols)
# After the policy, as isoline_core: its checks are spelled through the contracts seam too.
isoline_apply_language_features(isoline_symbols)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the symbol library's test binary.
    file(GLOB isolineSymbolsTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_symbols_test ${isolineSymbolsTestSources}
                   "${PROJECT_SOURCE_DIR}/src/isoline/dwarf/testing/DebugGuest.cpp"
                   testing/LiveGuest.cpp
                   testing/SourceClient.cpp
                   testing/SourceComments.cpp
                   testing/TestModule.cpp)
    # isoline::json reads the records of the debug guests, isoline::text makes modules, and the expressions are
    # read on a small stack.
    target_link_libraries(isoline_symbols_test PRIVATE isoline::symbols isoline::json isoline::text
                          isoline_small_stack_thread core::platform
                          Catch2::Catch2WithMain core::testing_dialogs)
    # Where tests/debug-guests/ is.
    target_compile_definitions(isoline_symbols_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_symbols_test TEST)
    # Five minutes natively, which ISOLINE_TEST_TIMEOUT_FACTOR multiplies under a sanitizer or an emulator.
    math(EXPR isolineSymbolsTestTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    add_test(NAME isoline_symbols_test COMMAND isoline_symbols_test "~[oracle]")
    # The [oracle] cases compare every line, function and instruction of the debug guests with LLVM's records:
    # about half of the time, so they run apart, and a slow lane shows which half is slow.
    add_test(NAME isoline_symbols_oracle_test COMMAND isoline_symbols_test "[oracle]")
    set_tests_properties(isoline_symbols_test isoline_symbols_oracle_test
                         PROPERTIES LABELS unit TIMEOUT ${isolineSymbolsTestTimeout})
endif()
