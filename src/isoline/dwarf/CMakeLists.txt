# SPDX-License-Identifier: Apache-2.0

# The debug information format DWARF, isoline::dwarf: reads versions 4 and 5 from sections in memory. A library
# of its own on the standard library alone, for what is built beside the engine (a debugger's view of the source);
# isoline_core never links it.
add_library(isoline_dwarf STATIC)
add_library(isoline::dwarf ALIAS isoline_dwarf)
target_sources(isoline_dwarf
    PRIVATE
        AddressIndex.cpp
        Attribute.cpp
        ByteReader.cpp
        DebugInfo.cpp
        # Not installed: what the reader's own sources share.
        detail/Abbreviations.cpp
        detail/Abbreviations.hpp
        detail/AddressList.cpp
        detail/AddressList.hpp
        detail/Context.hpp
        detail/Forms.cpp
        detail/Forms.hpp
        detail/Number.cpp
        detail/Number.hpp
        detail/Operators.cpp
        detail/Operators.hpp
        detail/Words.hpp
        Entry.cpp
        Error.cpp
        Expression.cpp
        LineTable.cpp
        Ranges.cpp
        Sections.cpp
        Unit.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            AddressIndex.hpp
            Attribute.hpp
            ByteReader.hpp
            Constants.hpp
            DebugInfo.hpp
            Entry.hpp
            Error.hpp
            Expression.hpp
            Limits.hpp
            LineTable.hpp
            Ranges.hpp
            Sections.hpp
            Unavailable.hpp
            Unit.hpp)
isoline_apply_target_policy(isoline_dwarf)
isoline_apply_language_features(isoline_dwarf)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the DWARF library's test binary.
    file(GLOB isolineDwarfTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_dwarf_test ${isolineDwarfTestSources} testing/DebugGuest.cpp)
    # isoline::json reads llvm-dwarfdump's records of the debug guests; the library itself never links it.
    target_link_libraries(isoline_dwarf_test PRIVATE isoline::dwarf isoline::json core::platform
                          Catch2::Catch2WithMain)
    # Where tests/debug-guests/ is.
    target_compile_definitions(isoline_dwarf_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_dwarf_test TEST)
    add_test(NAME isoline_dwarf_test COMMAND isoline_dwarf_test)
    math(EXPR isolineDwarfTestTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set_tests_properties(isoline_dwarf_test PROPERTIES LABELS unit TIMEOUT ${isolineDwarfTestTimeout})
endif()
