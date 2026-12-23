# SPDX-License-Identifier: Apache-2.0

# The source behind a module's code, isoline::symbols: files, lines, the logical call stack and variables, for a
# debugger's client. A library of its own on isoline::core and isoline::dwarf, so that an embedder that debugs no
# guest never links it; isoline_core never links it back.
add_library(isoline_symbols STATIC)

# The built-in rules of the formatters go into the library as an array of numbers: MSVC ends a string literal at
# 16,380 bytes. The file is ASCII (FormatterRules_test.cpp), so each byte is a `char`.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInRules.json")
file(READ BuiltInRules.json isolineBuiltInRules HEX)
string(LENGTH "${isolineBuiltInRules}" isolineBuiltInRulesBytes)
math(EXPR isolineBuiltInRulesBytes "${isolineBuiltInRulesBytes} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," isolineBuiltInRules "${isolineBuiltInRules}")
configure_file(detail/BuiltInRules.cpp.in "${CMAKE_CURRENT_BINARY_DIR}/BuiltInRules.cpp" @ONLY)

add_library(isoline::symbols ALIAS isoline_symbols)
target_sources(isoline_symbols
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/BuiltInRules.cpp"
        BuiltInRules.json
        # The headers here are not installed: no public one includes them.
        detail/BuiltInRules.cpp.in
        detail/BuiltInRules.hpp
        detail/Characters.cpp
        detail/Characters.hpp
        detail/CodeFunctions.cpp
        detail/CodeFunctions.hpp
        detail/DwarfValue.cpp
        detail/DwarfValue.hpp
        detail/Entries.cpp
        detail/Entries.hpp
        detail/Formatter.cpp
        detail/Formatter.hpp
        detail/FunctionIndex.cpp
        detail/FunctionIndex.hpp
        detail/FunctionView.cpp
        detail/FunctionView.hpp
        detail/Links.cpp
        detail/Links.hpp
        detail/Names.cpp
        detail/Names.hpp
        detail/Place.cpp
        detail/Place.hpp
        detail/QualifiedName.cpp
        detail/QualifiedName.hpp
        detail/ReadMeter.hpp
        detail/RuleReader.cpp
        detail/RuleReader.hpp
        detail/Rules.cpp
        detail/Rules.hpp
        detail/Scalar.cpp
        detail/Scalar.hpp
        detail/Steps.cpp
        detail/Steps.hpp
        detail/Type.cpp
        detail/Type.hpp
        detail/TypePattern.cpp
        detail/TypePattern.hpp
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
        FormatterRules.cpp
        FunctionUnits.cpp
        InlinedCalls.cpp
        LineIndex.cpp
        LinePlaces.cpp
        PathCover.cpp
        PausedGuestTarget.cpp
        SourceFiles.cpp
        SymbolSource.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            detail/RecentlyUsed.hpp
            DwarfSymbols.hpp
            FormatterRules.hpp
            FunctionUnits.hpp
            InlinedCalls.hpp
            LineIndex.hpp
            LinePlaces.hpp
            PathCover.hpp
            PausedGuestTarget.hpp
            SourceFiles.hpp
            SymbolSource.hpp
            Target.hpp)
target_link_libraries(isoline_symbols PUBLIC isoline::core isoline::dwarf isoline::json)
isoline_apply_target_policy(isoline_symbols)
# After the policy, as isoline_core: its checks are spelled through the contracts seam too.
isoline_apply_language_features(isoline_symbols)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the symbol library's test binary.
    file(GLOB isolineSymbolsTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_symbols_test ${isolineSymbolsTestSources}
                   "${PROJECT_SOURCE_DIR}/src/isoline/dwarf/testing/DebugGuest.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/dwarf/testing/ReadEverything.cpp"
                   testing/LiveGuest.cpp
                   testing/ReadEverything.cpp
                   testing/SourceClient.cpp
                   testing/SourceComments.cpp
                   testing/TestModule.cpp)
    target_link_libraries(isoline_symbols_test PRIVATE isoline::symbols isoline::text core::platform Catch2::Catch2WithMain
                          core::testing_dialogs)
    # Where tests/debug-guests/ is.
    target_compile_definitions(isoline_symbols_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_symbols_test TEST)
    # Apart: guests with some 2,000 changes, about as long as all other cases together.
    add_test(NAME isoline_symbols_test COMMAND isoline_symbols_test "~MutatedGuests.*")
    add_test(NAME isoline_symbols_test.MutatedGuests COMMAND isoline_symbols_test "MutatedGuests.*")
    # Under ASan each takes a minute or more of a processor, and many times that where many share the machine: the
    # changed guests took 292 seconds at nice 19 beside other builds.
    set_tests_properties(isoline_symbols_test isoline_symbols_test.MutatedGuests PROPERTIES
                         LABELS unit TIMEOUT 900)
endif()
