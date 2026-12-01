# SPDX-License-Identifier: Apache-2.0
#
# hello: compiles hello.wat to a binary at run time, loads it with the best engine the host has, defines its
# import env.log as a host function, and calls greet() and fib().

add_executable(hello main.cpp)
# isoline::text alone: it links isoline::core itself. Naming core before it too would put libisoline_core.a on the
# link line twice (core, text, core), which Apple's linker warns about.
target_link_libraries(hello PRIVATE isoline::text)
# The default guest, read at run time: the repository holds its text, never a binary.
target_compile_definitions(hello PRIVATE ISOLINE_EXAMPLE_HELLO_WAT="${CMAKE_CURRENT_SOURCE_DIR}/hello.wat")
isoline_example_policy(hello)

## @brief Registers the CTest @p name: hello run with ARGS (under the cross build's emulator, if any), which
## must exit with EXIT and write what the regexes STDOUT and STDERR match (ExpectRun.cmake).
##
## hello_test(<name> EXIT <status> [STDOUT <regex>] [STDERR <regex>] [ARGS <argument>...])
function(hello_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "EXIT;STDOUT;STDERR" "ARGS")
    set(checks "-DEXIT=${arg_EXIT}")
    foreach(stream IN ITEMS STDOUT STDERR)
        if(DEFINED arg_${stream})
            list(APPEND checks "-D${stream}=${arg_${stream}}")
        endif()
    endforeach()
    list(JOIN arg_ARGS ";" arguments)
    add_test(NAME ${name}
             COMMAND "${CMAKE_COMMAND}" "-DCOMMAND=$<TARGET_FILE:hello>;${arguments}" ${checks}
                     # A cross build's emulator, which CTest would put before hello itself but not before
                     # this script's hello.
                     "-DEMULATOR=$<JOIN:$<TARGET_PROPERTY:hello,CROSSCOMPILING_EMULATOR>,|>"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/ExpectRun.cmake")
    set_tests_properties(${name} PROPERTIES LABELS "unit;example")
endfunction()

# What every run must print: the greeting the guest logs through the host, and fib(10) and fib(50).
set(helloOutput "Hello from WebAssembly!\nfib\\(10\\) = 55\nfib\\(50\\) = 12586269025\n$")

# The run that picks the engine itself, then one per engine: the interpreters run everywhere, the compiled
# engine where this build has a backend for the host (inside Isoline's tree, which knows; standalone, the
# default run covers it).
hello_test(example.hello EXIT 0 STDOUT "^engine: [a-z]+ \\([^\n]*\\)\n${helloOutput}" STDERR "^$")
set(helloEngines reference interpreter)
get_property(hostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(hostRunsCompiledCode)
    list(APPEND helloEngines compiled)
endif()
foreach(engine IN LISTS helloEngines)
    hello_test(example.hello.${engine} ARGS --engine ${engine} EXIT 0
               STDOUT "^engine: ${engine} \\(chosen by --engine\\)\n${helloOutput}" STDERR "^$")
endforeach()

# The ways it fails, each in words on stderr and with exit status 1, having printed nothing, or only the engine
# it chose; and its usage, on stdout alone.
set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
set(engineLine "^engine: [a-z]+ \\([^\n]*\\)\n$")
hello_test(example.hello.help ARGS --help EXIT 0 STDOUT "^usage: hello [^\n]*\n$" STDERR "^$")
hello_test(example.hello.unknown-engine ARGS --engine turbo EXIT 1 STDOUT "^$"
           STDERR "^hello: unknown engine 'turbo'\nusage: hello [^\n]*\n$")
hello_test(example.hello.missing-file ARGS "${fixtures}/missing.wat" EXIT 1 STDOUT "^$"
           STDERR "^hello: error: cannot open '[^']*/missing.wat': [^\n]*\n$")
hello_test(example.hello.directory ARGS "${fixtures}" EXIT 1 STDOUT "^$"
           STDERR "^hello: error: cannot read '[^']*/fixtures': it is not a regular file\n$")
hello_test(example.hello.malformed ARGS "${fixtures}/malformed.wat" EXIT 1 STDOUT "^$"
           STDERR "^hello: error: [^\n]*/malformed.wat:4:[0-9]+: unknown operator i32.bogus\n$")
hello_test(example.hello.invalid ARGS "${fixtures}/invalid.wat" EXIT 1 STDOUT "${engineLine}"
           STDERR "^hello: error: cannot load '[^']*/invalid.wat': invalid module: type mismatch[^\n]*\n$")
hello_test(example.hello.unlinkable ARGS "${fixtures}/unlinkable.wat" EXIT 1 STDOUT "${engineLine}"
           STDERR "^hello: error: cannot instantiate '[^']*/unlinkable.wat': cannot link import 0: [^\n]+\n$")
hello_test(example.hello.trap ARGS "${fixtures}/trap.wat" EXIT 1 STDOUT "${engineLine}"
           STDERR "^hello: error: greet\\(\\) failed: the guest trapped: unreachable\n$")
hello_test(example.hello.out-of-bounds ARGS "${fixtures}/out-of-bounds.wat" EXIT 1 STDOUT "${engineLine}"
           STDERR "^hello: error: greet\\(\\) failed: env.log was given bytes outside the guest's memory\n$")
