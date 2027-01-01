# SPDX-License-Identifier: Apache-2.0

# The ahead-of-time cache, isoline::cache: engine-free, so that an embedder's process that never runs the
# engine (Contour's main process) derives keys and checks objects with it. It links core-cpp and nothing of
# the engine; isoline_core will link it, never the reverse. Its BuildIdentity.cpp is generated at build
# time from BuildIdentity.cpp.in by isoline_build_identity() (cmake/IsolineBuildIdentity.cmake), which
# src/isoline/CMakeLists.txt calls once every target of the engine exists.
add_library(isoline_cache STATIC)
add_library(isoline::cache ALIAS isoline_cache)
target_sources(isoline_cache
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            BuildIdentity.hpp
            Cache.hpp
            CacheKey.hpp
            CacheStorage.hpp
            detail/ContendedErrors.hpp
            detail/FileTime.hpp
            detail/Hex.hpp
            detail/OwnerOnlyDirectory.hpp
            detail/PathNames.hpp
            Digest.hpp
            detail/Secret.hpp
            detail/StaleTemporaries.hpp
            detail/StorageSupport.hpp
            DirectoryCacheStorage.hpp
            Envelope.hpp
            IdentityEncoding.hpp
            InMemoryCacheStorage.hpp
            KeyCustody.hpp
            KeyError.hpp
            KeyId.hpp
            MacKey.hpp
            ObjectError.hpp
    PRIVATE
        Cache.cpp
        CacheKey.cpp
        # Not installed: how a key and an envelope spell a number and a list of context slot imports.
        detail/ContextSlotEncoding.cpp
        detail/ContextSlotEncoding.hpp
        detail/LittleEndian.hpp
        # Not installed: the envelope's seams and its unauthenticated parser (P8 D11), which only the roots
        # the lint parse-object-roots names call.
        detail/EnvelopeSeams.hpp
        detail/ParseObject.hpp
        CacheStorage.cpp
        detail/OwnerOnlyDirectory.cpp
        detail/PathNames.cpp
        detail/StaleTemporaries.cpp
        DirectoryCacheStorage.cpp
        Envelope.cpp
        IdentityEncoding.cpp
        InMemoryCacheStorage.cpp
        KeyCustody.cpp
        MacKey.cpp)
# Which refusals mean another program holds an entry open differs per OS (detail/ContendedErrors.hpp).
# The row this build does not select is the cache's on another platform, and hashed there.
isoline_build_identity_alternatives(TARGET isoline_cache
    FILES detail/ContendedErrorsPosix.cpp detail/ContendedErrorsWindows.cpp)
if(WIN32)
    target_sources(isoline_cache PRIVATE detail/ContendedErrorsWindows.cpp)
else()
    target_sources(isoline_cache PRIVATE detail/ContendedErrorsPosix.cpp)
endif()
# The engine identity is isoline_identity's (P8 D1), the one engine-free target of the engine's this links.
target_link_libraries(isoline_cache PUBLIC isoline::identity core::base core::async core::fs core::platform)
isoline_apply_target_policy(isoline_cache)
isoline_apply_language_features(isoline_cache)

# Engine-free (P8 rule 0), at configure time: the link closure of isoline_cache, and of its link probe, holds
# no Isoline target but isoline_cache and isoline_identity, so that isoline_core, which maps executable memory
# and installs fault handlers, cannot reach a process that only keys and checks objects.
function(isoline_check_engine_free_closure target)
    _isoline_build_identity_closure(${target} closure)
    list(REMOVE_ITEM closure ${target} isoline_cache isoline_identity)
    if(closure)
        list(JOIN closure ", " closure)
        message(FATAL_ERROR "engine-free: ${target} links ${closure}; isoline_cache's closure holds isoline_identity "
                            "and core-cpp alone")
    endif()
endfunction()
# Called from src/isoline/CMakeLists.txt, once every link edge of the engine's targets is declared.

if(ISOLINE_TESTING)
    # The link probe (testing/LinkProbe.cpp): every public function of isoline_identity and isoline_cache,
    # linked against isoline_cache alone, whose symbols the lint cache-engine-free (tests/CMakeLists.txt)
    # reads. Tasks 4 to 7 add the functions they add.
    add_executable(isoline_cache_link_probe testing/LinkProbe.cpp)
    target_link_libraries(isoline_cache_link_probe PRIVATE isoline::cache)
    isoline_apply_target_policy(isoline_cache_link_probe)

    # What the cache's tests share, linked into no shipped binary: a counting random source, the storage
    # fixture and the platform facts, over isoline::testing's file-system fixtures and fault injection.
    add_library(isoline_cache_testing STATIC
        testing/CacheTestSupport.cpp
        testing/CacheTestSupport.hpp
        testing/FixedKey.cpp
        testing/FixedKey.hpp
        testing/PlatformFacts.hpp
        testing/SealWithBuild.cpp
        testing/SealWithBuild.hpp
        testing/StorageTestSupport.cpp
        testing/StorageTestSupport.hpp)
    if(WIN32)
        target_sources(isoline_cache_testing PRIVATE testing/windows/PlatformFacts.cpp)
    else()
        target_sources(isoline_cache_testing PRIVATE testing/posix/PlatformFacts.cpp)
    endif()
    target_include_directories(isoline_cache_testing PUBLIC "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(isoline_cache_testing PUBLIC isoline::cache isoline_file_testing core::testing)
    isoline_apply_target_policy(isoline_cache_testing)

    # Every *_test.cpp in this directory is one translation unit of the cache's test binary, and those of
    # posix/ on POSIX systems (file modes, FIFOs) and of windows/ on Windows (owners and DACLs).
    file(GLOB isolineCacheTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    if(WIN32)
        file(GLOB isolineCachePlatformTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/windows/*_test.cpp")
    elseif(UNIX)
        file(GLOB isolineCachePlatformTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/posix/*_test.cpp")
    endif()
    add_executable(isoline_cache_test ${isolineCacheTestSources} ${isolineCachePlatformTestSources})
    target_link_libraries(isoline_cache_test PRIVATE isoline::cache isoline_cache_testing core::platform
                                                     Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_cache_test TEST)
    add_test(NAME isoline_cache_test COMMAND isoline_cache_test)
    set_tests_properties(isoline_cache_test PROPERTIES LABELS unit TIMEOUT 120)

    # The hidden [.large] case hashes a module past the default cap several times, a minute under ASan: it
    # runs on request only, as `ctest -L large` (the presets leave the label out, as they do perf's).
    add_test(NAME isoline_cache_large COMMAND isoline_cache_test "[.large]")
    set_tests_properties(isoline_cache_large PROPERTIES LABELS large TIMEOUT 600)

    # A key directory component that is no single name is a contract violation, which ends the process: each
    # hidden [.precondition] case runs on its own, its fail handler reports the precondition and exits with
    # success, and the case passes only when that report is what ended it.
    foreach(preconditionCase IN ITEMS refusesASlashInAComponent refusesADotComponent refusesADotDotComponent)
        add_test(NAME isoline_cache_precondition.${preconditionCase}
                 COMMAND isoline_cache_test "Key.${preconditionCase}")
        set_tests_properties(isoline_cache_precondition.${preconditionCase} PROPERTIES
                             LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] std::ranges::all_of[(]keyDirectory, detail::isNativeName[)]")
    endforeach()

    # A cache directory path that is empty or holds a component that is no single name is a contract violation
    # too, the same way.
    foreach(preconditionCase IN ITEMS refusesAnEmptyPath refusesADotDotComponent)
        add_test(NAME isoline_cache_precondition.storage.${preconditionCase}
                 COMMAND isoline_cache_test "DirectoryStorage.${preconditionCase}")
        set_tests_properties(isoline_cache_precondition.storage.${preconditionCase} PROPERTIES
                             LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] (!path[.]empty[(][)]|std::ranges::all_of[(]path, detail::isNativeName[)])")
    endforeach()

    # Sealing module bytes that are not the source's is a contract violation too, the same way.
    add_test(NAME isoline_cache_precondition.envelope.sealRefusesModuleBytesOfAnotherModule
             COMMAND isoline_cache_test "Envelope.sealRefusesModuleBytesOfAnotherModule")
    set_tests_properties(isoline_cache_precondition.envelope.sealRefusesModuleBytesOfAnotherModule PROPERTIES
                         LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] matchesSource[(]contents[.]source, contents[.]moduleBytes[)]")

    # Sealing an object that no reader of its limits (the default ones, or those given) accepts is a contract
    # violation too.
    foreach(preconditionCase IN ITEMS sealRefusesAPayloadNoReaderWouldAccept sealRefusesWhatItsLimitsRefuse)
        add_test(NAME isoline_cache_precondition.envelope.${preconditionCase}
                 COMMAND isoline_cache_test "Envelope.${preconditionCase}")
        set_tests_properties(isoline_cache_precondition.envelope.${preconditionCase} PROPERTIES
                             LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] fitsTheLimits[(]limits, identity[.]size[(][)], contextSlots[.]size[(][)], contents[.]moduleBytes[.]size[(][)], contents[.]payload[.]size[(][)][)]")
    endforeach()

    # Sealing an identity no verifier decodes (an object every run would refuse and recompile) is one too.
    add_test(NAME isoline_cache_precondition.envelope.sealRefusesANonCanonicalIdentity
             COMMAND isoline_cache_test "Envelope.sealRefusesANonCanonicalIdentity")
    set_tests_properties(isoline_cache_precondition.envelope.sealRefusesANonCanonicalIdentity PROPERTIES
                         LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] isCanonicalIdentity[(]contents[.]identity[)]")

    # Sealing context slot imports no verifier decodes is one too.
    add_test(NAME isoline_cache_precondition.envelope.sealRefusesContextSlotsOutOfOrder
             COMMAND isoline_cache_test "Envelope.sealRefusesContextSlotsOutOfOrder")
    set_tests_properties(isoline_cache_precondition.envelope.sealRefusesContextSlotsOutOfOrder PROPERTIES
                         LABELS unit TIMEOUT 60 PASS_REGULAR_EXPRESSION "Precondition failed[.] hasReadableContextSlots[(]contents[.]source[)]")

    # Native Windows only: the hidden [.windows-native] cases need an elevated token, owners and DACLs,
    # which Wine has not; under Wine they skip, which Catch2 reports with exit code 4.
    if(WIN32)
        add_test(NAME isoline_cache_windows_native COMMAND isoline_cache_test "[.windows-native]")
        set_tests_properties(isoline_cache_windows_native PROPERTIES
                             LABELS "unit;windows-native" TIMEOUT 120 SKIP_RETURN_CODE 4)
    endif()

    # The key's wipe, seen as the coroutine frame holding it is freed: the global allocation functions are
    # replaced (core-cpp's ReplacedGlobalAllocation, a source no installed core-cpp has), so the case is a binary of
    # its own, where this build compiles core-cpp. Not under TSan, whose
    # runtime defines those functions itself (the link refuses a second definition), as core-cpp skips its own
    # replacing cases under a sanitizer; ASan's runtime yields to the replacement, so its lane keeps the case.
    if(NOT ISOLINE_SANITIZE STREQUAL "thread" AND ISOLINE_CORE_CPP_FROM_SOURCE)
        add_executable(isoline_cache_wipe_test
            allocation/KeyWipe_test.cpp
            "${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}/src/core/testing/ReplacedGlobalAllocation.cpp")
        target_link_libraries(isoline_cache_wipe_test PRIVATE isoline::cache isoline_cache_testing
                                                              Catch2::Catch2WithMain)
        isoline_apply_target_policy(isoline_cache_wipe_test TEST)
        add_test(NAME isoline_cache_wipe_test COMMAND isoline_cache_wipe_test)
        set_tests_properties(isoline_cache_wipe_test PROPERTIES LABELS unit TIMEOUT 120)
    endif()

    # A read refused for its size, seen by the peak of the bytes live meanwhile: the global allocation
    # functions are replaced (core-cpp's ReplacedGlobalAllocation), so the case is a binary of its own. Not
    # under TSan, for the reason the wipe case above gives.
    if(NOT ISOLINE_SANITIZE STREQUAL "thread" AND ISOLINE_CORE_CPP_FROM_SOURCE)
        add_executable(isoline_cache_allocation_test
            allocation/StorageReadPeak_test.cpp
            "${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}/src/core/testing/ReplacedGlobalAllocation.cpp")
        target_link_libraries(isoline_cache_allocation_test PRIVATE isoline::cache isoline_cache_testing
                                                                    Catch2::Catch2WithMain)
        isoline_apply_target_policy(isoline_cache_allocation_test TEST)
        add_test(NAME isoline_cache_allocation_test COMMAND isoline_cache_allocation_test)
        set_tests_properties(isoline_cache_allocation_test PROPERTIES LABELS unit TIMEOUT 120)
    endif()
endif()
